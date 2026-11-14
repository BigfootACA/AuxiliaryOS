/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"
#include<kernel/core/of.h>
#include<kernel/soc/cpu.h>

/* The cpu-map cluster index of a core, used as its efficiency class. */
static uint8_t cluster_of(const cpu*processor){
	fdt tree=of_node_get_fdt((of_node*)&processor->of);
	int map,cluster,index=0;
	if(!tree||processor->of.node<0||(map=fdt_path_offset(tree,"/cpus/cpu-map"))<0)return 0;
	uint32_t phandle=fdt_get_phandle(tree,processor->of.node);
	if(!phandle)return 0;
	fdt_for_each_subnode(cluster,tree,map){
		int core;
		fdt_for_each_subnode(core,tree,cluster){
			int length;
			const fdt32_t*target=fdt_getprop(tree,core,"cpu",&length);
			if(target&&length==sizeof(*target)&&fdt32_to_cpu(*target)==phandle)return (uint8_t)index;
		}
		index++;
	}
	return 0;
}

static int collect_cpus(const acpi_description_context*context,acpi_description_builder*builder){
	if(context->view!=ACPI_RESOURCE_VIEW_PHYSICAL)return EPERM;
	int error;
	unsigned count=0;
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		const cpu*processor=cpus_virt_map[i];
		if(!processor||processor->status==CPU_INVALID)continue;
		acpi_object_description object={.kind=ACPI_OBJECT_CPU,.uid=i};
		snprintf(object.name,sizeof(object.name),"C%03X",i);
		object.cpu.mpidr=processor->cpu_id&UINT64_C(0x000000ff00ffffff);
		object.cpu.enabled=processor->status==CPU_RUNNING||processor->status==CPU_STOPPED;
		object.cpu.efficiency=cluster_of(processor);
		acpi_object_token token;
		if((error=acpi_description_add(builder,&object,&token)))return error;
		count++;
	}
	return count?0:ENODEV;
}

static const acpi_driver_description cpu_description={
	.source=ACPI_DESCRIPTION_PLATFORM,
	.driver_id="cpu",
	.collect=collect_cpus,
	.order=0,
};
INITDATA(cpu_description,INITDATA_ACPI_DESCRIPTION,&cpu_description);

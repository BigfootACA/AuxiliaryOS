/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Processor containers: \_SB.SYSM holds one container per cluster. */

#include"acpi-dt.h"
#include<stdio.h>

#define CPU_SYSTEM_NAME "SYSM"
#define CPU_CONTAINER_HID "ACPI0010"
#define CPU_PROCESSOR_HID "ACPI0007"
#define CPU_SYSTEM_UID 0x00100000
#define CPU_CLUSTER_UID_BASE 0x00110000
#define CPU_STA_PRESENT 0x0f
#define CPU_STA_DISABLED 0x0d
#define CPU_MAX_PER_CLUSTER 100

static void cpu_begin(aml_bytes*scope,acpi_dt_context*context){
	aml_bytes system,cluster,processor;
	char name[5],path[ACPI_NAMESPACE_PATH_MAX];
	const acpi_dt_topology*topology=&context->topology;
	if(!topology->core_count)return;
	aml_bytes_init(&system);
	aml_gen_name_string8(&system,"_HID",CPU_CONTAINER_HID);
	aml_gen_name_integer(&system,"_UID",CPU_SYSTEM_UID);
	dsdt_add_container_lpi(&system,context,topology->cores[0].node,DSDT_LPI_LEVEL_SYSTEM,0);
	for(size_t index=0;index<topology->cluster_count;index++){
		size_t i;
		for(i=0;i<topology->core_count;i++)if(topology->cores[i].cluster==index&&topology->cores[i].enabled)break;
		if(i==topology->core_count){
			acpi_dt_info("cluster %zu has no enabled core; no container",index);
			continue;
		}
		aml_bytes_init(&cluster);
		aml_gen_name_string8(&cluster,"_HID",CPU_CONTAINER_HID);
		aml_gen_name_integer(&cluster,"_UID",CPU_CLUSTER_UID_BASE+index);
		aml_gen_name_integer(&cluster,"_STA",CPU_STA_PRESENT);
		for(i=0;i<topology->core_count;i++)if(topology->cores[i].cluster==index){
			dsdt_add_container_lpi(&cluster,context,topology->cores[i].node,DSDT_LPI_LEVEL_CLUSTER,index);
			break;
		}
		size_t seat=0;
		for(i=0;i<topology->core_count;i++){
			const acpi_dt_core*core=topology->cores+i;
			if(core->cluster!=index)continue;
			if(seat>=CPU_MAX_PER_CLUSTER){
				acpi_dt_error("cluster %zu has more than %u cores; the rest have no name",index,CPU_MAX_PER_CLUSTER);
				break;
			}
			aml_bytes_init(&processor);
			aml_gen_name_string8(&processor,"_HID",CPU_PROCESSOR_HID);
			aml_gen_name_integer(&processor,"_UID",core->uid);
			aml_gen_name_integer(&processor,"_STA",core->enabled?CPU_STA_PRESENT:CPU_STA_DISABLED);
			dsdt_add_processor_lpi(&processor,context,core->node,index,seat);
			dsdt_device_name(name,"CPU","CP",seat);
			dsdt_add_tree_path(&processor,context->fdt,core->node);
			aml_gen_device(&cluster,name,&processor);
			aml_bytes_free(&processor);
			dsdt_device_name(name,"CLS","CL",index);
			snprintf(path,sizeof(path),"%s.%s.%s",DSDT_SYSTEM_BUS,CPU_SYSTEM_NAME,name);
			dsdt_device_name(name,"CPU","CP",seat);
			acpi_namespace_record(&context->namespace,core->node,path,name);
			seat++;
		}
		dsdt_device_name(name,"CLS","CL",index);
		aml_gen_device(&system,name,&cluster);
		aml_bytes_free(&cluster);
	}
	aml_gen_device(scope,CPU_SYSTEM_NAME,&system);
	aml_bytes_free(&system);
}

const acpi_dt_driver acpi_dt_driver_cpu={
	.name="processors",
	.begin=cpu_begin,
};

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"
#include<kernel/soc/cpu.h>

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
		acpi_object_token token;
		if((error=acpi_description_add(builder,&object,&token)))return error;
		count++;
	}
	return count?0:ENODEV;
}

static const acpi_driver_description cpu_description={.source=ACPI_DESCRIPTION_PLATFORM,.collect=collect_cpus};
INITDATA(cpu_description,INITDATA_ACPI_DESCRIPTION,&cpu_description);

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"
#include<kernel/soc/cpu.h>

static int describe_pmu(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	(void)context;
	acpi_object_description object={.kind=ACPI_OBJECT_PMU};
	irq_type type;
	int error=acpi_driver_gsi(&dev->of,0,&object.pmu.gsi,&type);
	if(error)return error==ENOENT?0:error;
	/* Per-CPU SPIs need interrupt-affinity, which is not described yet. */
	if(object.pmu.gsi<16||object.pmu.gsi>=32)return 0;
	object.pmu.edge=type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_EDGE_FALLING;
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		acpi_object_token token;
		if(!cpus_virt_map[i])continue;
		/* A PPI partition of another PMU node may already own this CPU. */
		if(!acpi_description_find(builder,ACPI_OBJECT_PMU,i,&token))continue;
		object.uid=i;
		if((error=acpi_description_add(builder,&object,&token)))return error;
	}
	return 0;
}

static const driver_acpi_ops pmu_ops={.describe=describe_pmu};
REGISTER_DRIVER_ACPI(pmu_description,"arm-pmuv3",&pmu_ops);

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"

static int describe_timer(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	(void)context;
	acpi_object_description object={.kind=ACPI_OBJECT_TIMER};
	fdt tree=of_node_get_fdt(&dev->of);
	if(!tree)return ENODEV;
	bool always_on=fdt_getprop(tree,dev->of.node,"always-on",NULL)!=NULL;
	for(unsigned i=0;i<ACPI_TIMER_INDEX_COUNT;i++){
		irq_type type;
		int error=acpi_driver_gsi(&dev->of,i,&object.timer.gsi[i],&type);
		if(error==ENOENT&&i==ACPI_TIMER_HYPERVISOR)continue;
		if(error)return error;
		if(type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_EDGE_FALLING)object.timer.flags[i]|=ACPI_TIMER_INTERRUPT_EDGE;
		if(type==IRQ_TYPE_LEVEL_LOW||type==IRQ_TYPE_EDGE_FALLING)object.timer.flags[i]|=ACPI_TIMER_INTERRUPT_LOW;
		if(always_on)object.timer.flags[i]|=ACPI_TIMER_ALWAYS_ON;
	}
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static const driver_acpi_ops timer_ops={.describe=describe_timer};
REGISTER_DRIVER_ACPI(timer_description,"arm-arch-timer",&timer_ops);

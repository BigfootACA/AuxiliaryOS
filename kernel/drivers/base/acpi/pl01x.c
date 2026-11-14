/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"
#include<kernel/core/of.h>
#include"../../serial/pl01x-private.h"

static bool chosen_console(device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	if(!tree)return false;
	int chosen=of_path_offset(tree,"/chosen"),length;
	if(chosen<0)return dev->features.early;
	const char*stdout_path=fdt_getprop(tree,chosen,"stdout-path",&length);
	if(!stdout_path)stdout_path=fdt_getprop(tree,chosen,"linux,stdout-path",&length);
	if(!stdout_path||length<=0||!memchr(stdout_path,0,length))return dev->features.early;
	char name[256];
	size_t size=strcspn(stdout_path,":");
	if(!size||size>=sizeof(name))return false;
	memcpy(name,stdout_path,size);
	name[size]=0;
	const char*path=name[0]=='/'?name:fdt_get_alias(tree,name);
	return path&&of_path_offset(tree,path)==dev->of.node;
}

static int describe_pl01x(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	(void)context;
	struct pl01x_port*port=dev->data;
	if(!port||!port->pl011)return ENOTSUP;
	acpi_object_description object={.kind=ACPI_OBJECT_UART};
	spinlock_lock(&dev->lock);
	if(dev->res){
		object.uart.base=dev->res->real;
		object.uart.size=dev->res->length;
	}
	spinlock_unlock(&dev->lock);
	if(!object.uart.size)return ENODEV;
	object.uart.type=ACPI_SERIAL_PL011;
	object.uart.width=port->mem32?ACPI_SERIAL_32BIT:ACPI_SERIAL_8BIT;
	object.uart.console=chosen_console(dev);
	object.uid=object.uart.console?0:(uint32_t)(object.uart.base^(object.uart.base>>32));
	if(object.uart.console)memcpy(object.name,"COM0",5);
	else snprintf(object.name,sizeof(object.name),"U%03X",object.uid&0xfff);
	irq_type type;
	int error=acpi_driver_gsi(&dev->of,0,&object.uart.gsi,&type);
	if(error)return error;
	if(type==IRQ_TYPE_EDGE_RISING)object.uart.edge=true;
	else if(type!=IRQ_TYPE_LEVEL_HIGH&&type!=IRQ_TYPE_NONE)return ENOTSUP;
	serial_configuration configuration;
	if(!pl01x_get_configuration(dev,&configuration)&&configuration.baud_rate<=UINT32_MAX)object.uart.baud=configuration.baud_rate;
	(void)of_read_u32(&dev->of,"clock-frequency",&object.uart.clock);
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static const driver_acpi_ops pl01x_ops={.describe=describe_pl01x};
REGISTER_DRIVER_ACPI(pl01x_description,"arm-pl01x",&pl01x_ops);

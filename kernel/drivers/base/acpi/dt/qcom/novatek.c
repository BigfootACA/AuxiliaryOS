/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Novatek NT36532 SPI touchscreen (NTVT). */

#include"../acpi-dt.h"

#define NOVATEK_HID "CLFN0001"
#define NOVATEK_DEFAULT_SPEED 19200000
#define NOVATEK_BITS 8
#define NOVATEK_DT_IRQ_RISING 1
#define NOVATEK_DT_IRQ_FALLING 2
#define NOVATEK_DT_IRQ_BOTH 3
#define NOVATEK_DT_IRQ_LOW 8

static const char*const novatek_compatible[]={"novatek,nt36532",NULL};
static const char*const novatek_supplies[]={"vddio-supply"};

static bool novatek_add_strap(aml_bytes*resources,acpi_dt_context*context,int node,const char**gpio_path){
	const uint32_t*cells=acpi_dt_gpio_cells(context->fdt,node,"lcd-id-gpios","novatek,lcd_id-gpio");
	if(!cells)return false;
	int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[0]));
	*gpio_path=controller>=0?acpi_namespace_lookup(&context->namespace,controller):NULL;
	uint32_t pin=fdt32_to_cpu(cells[1]);
	if(!*gpio_path||pin>UINT16_MAX)return false;
	aml_gen_rd_gpio_io(resources,(uint16_t)pin,(fdt32_to_cpu(cells[2])&1)!=0,*gpio_path);
	return true;
}

static bool novatek_add_interrupt(aml_bytes*resources,acpi_dt_context*context,int node,const char*gpio_path){
	uint16_t flags;
	int length;
	const uint32_t*parent=fdt_getprop(context->fdt,node,"interrupt-parent",&length);
	const uint32_t*cells=fdt_getprop(context->fdt,node,"interrupts",&length);
	const uint32_t*line=acpi_dt_gpio_cells(context->fdt,node,"irq-gpios","novatek,irq-gpio");
	uint32_t type;
	if(parent&&cells&&length==(int)(2*sizeof(uint32_t)))type=fdt32_to_cpu(cells[1]);
	else if(line){
		/* The vendor binding names the line as a GPIO; its driver takes the rising edge. */
		parent=line,cells=line+1;
		type=NOVATEK_DT_IRQ_RISING;
	}else return false;
	int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(parent[0]));
	const char*controller_path=controller>=0?acpi_namespace_lookup(&context->namespace,controller):NULL;
	uint32_t pin=fdt32_to_cpu(cells[0]);
	if(!controller_path||strcmp(controller_path,gpio_path)||pin>UINT16_MAX)return false;
	switch(type){
		case NOVATEK_DT_IRQ_RISING:flags=AML_RD_GPIO_INT_EDGE;break;
		case NOVATEK_DT_IRQ_FALLING:flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_LOW;break;
		case NOVATEK_DT_IRQ_BOTH:flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_BOTH;break;
		case NOVATEK_DT_IRQ_LOW:flags=AML_RD_GPIO_INT_ACTIVE_LOW;break;
		default:flags=0;break;
	}
	aml_gen_rd_gpio_int(resources,(uint16_t)pin,flags,0,controller_path,NULL,0);
	return true;
}

static void novatek_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources;
	const char*bus_path,*gpio_path=NULL,*dependencies[4];
	uint64_t select,speed;
	const void*fdt=context->fdt;
	if(!claimed)return;
	int node=acpi_dt_find_compatible(fdt,novatek_compatible[0]);
	if(node<0)return;
	int bus=acpi_dt_parent(fdt,node);
	bus_path=bus>=0?acpi_namespace_lookup(&context->namespace,bus):NULL;
	if(!bus_path||acpi_dt_get_integer(fdt,node,"reg",&select)||select>UINT16_MAX){
		acpi_dt_warn("%s has no published SPI bus",fdt_get_name(fdt,node,NULL));
		return;
	}
	if(acpi_dt_get_integer(fdt,node,"spi-max-frequency",&speed)||!speed||speed>UINT32_MAX)speed=NOVATEK_DEFAULT_SPEED;
	aml_bytes_init(&resources);
	aml_gen_rd_spi(
		&resources,(uint16_t)select,(uint32_t)speed,NOVATEK_BITS,
		fdt_getprop(fdt,node,"spi-cpha",NULL)?1:0,fdt_getprop(fdt,node,"spi-cpol",NULL)?1:0,bus_path
	);
	if(!novatek_add_strap(&resources,context,node,&gpio_path)||!novatek_add_interrupt(&resources,context,node,gpio_path)){
		acpi_dt_warn("%s lacks its panel strap or interrupt",fdt_get_name(fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",NOVATEK_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dependencies[0]=bus_path;
	dependencies[1]=gpio_path;
	dependencies[2]=SPMI_REGISTER_READ_DEVICE;
	dependencies[3]=DSDT_FIRMWARE_PATH;
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	dsdt_add_supply_ready(&device,fdt,node,novatek_supplies,ARRAY_SIZE(novatek_supplies));
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,DSDT_NOVATEK_DEVICE,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,DSDT_NOVATEK_DEVICE);
	acpi_dt_info(
		"%s is %s on %s chip select %u at %u Hz",DSDT_NOVATEK_DEVICE,NOVATEK_HID,bus_path,(unsigned)select,(unsigned)speed
	);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

const acpi_dt_driver acpi_dt_driver_novatek={
	.name="novatek",
	.compatible=novatek_compatible,
	.end=novatek_end,
};

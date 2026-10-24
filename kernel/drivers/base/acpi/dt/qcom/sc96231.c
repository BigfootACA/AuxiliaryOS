/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SouthChip SC96231 wireless reverse-charging transmitter (WLTX). */

#include"../acpi-dt.h"

#define SC96231_HID "CLFN0005"
#define SC96231_DEVICE "WLTX"
#define SC96231_DEFAULT_SPEED 400000
#define SC96231_DT_IRQ_RISING 1
#define SC96231_DT_IRQ_FALLING 2
#define SC96231_DT_IRQ_BOTH 3
#define SC96231_DT_IRQ_LOW 8

static const char*const sc96231_compatible[]={"southchip,sc96231",NULL};

static bool sc96231_add_gpio(aml_bytes*resources,acpi_dt_context*context,int node,const char*property,const char**controller_path){
	const uint32_t*cells=acpi_dt_gpio_cells(context->fdt,node,property,NULL);
	if(!cells)return false;
	int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[0]));
	if(controller<0)return false;
	uint32_t pin=fdt32_to_cpu(cells[1]),flags=fdt32_to_cpu(cells[2]);
	if(pin>UINT16_MAX)return false;
	*controller_path=acpi_namespace_lookup(&context->namespace,controller);
	if(!*controller_path)return false;
	aml_gen_rd_gpio_io(resources,(uint16_t)pin,(flags&1)!=0,*controller_path);
	return true;
}

/* The vendor binding gives each pen hall sensor a line of its own. */
static const char*const sc96231_vendor_halls[]={
	"hall3-int","hall4-int","hall-ppe-int","hall3-s-int","hall4-s-int","hall-ppe-s-int",
};

static void sc96231_add_halls(aml_bytes*resources,acpi_dt_context*context,int node){
	int length;
	const uint32_t*cells=fdt_getprop(context->fdt,node,"pen-hall-gpios",&length);
	if(!cells){
		for(size_t i=0;i<ARRAY_SIZE(sc96231_vendor_halls);i++){
			const uint32_t*line=acpi_dt_gpio_cells(context->fdt,node,sc96231_vendor_halls[i],NULL);
			int controller=line?acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(line[0])):-1;
			const char*path=controller>=0?acpi_namespace_lookup(&context->namespace,controller):NULL;
			if(path&&fdt32_to_cpu(line[1])<=UINT16_MAX)
				aml_gen_rd_gpio_input(resources,(uint16_t)fdt32_to_cpu(line[1]),AML_RD_GPIO_PULL_UP,path);
		}
		return;
	}
	if(length<=0||length%(int)(3*sizeof(uint32_t)))return;
	for(int index=0;index<length/(int)(3*sizeof(uint32_t));index++){
		int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[index*3]));
		uint32_t pin=fdt32_to_cpu(cells[index*3+1]);
		const char*path=controller>=0?acpi_namespace_lookup(&context->namespace,controller):NULL;
		if(!path||pin>UINT16_MAX)continue;
		aml_gen_rd_gpio_input(resources,(uint16_t)pin,AML_RD_GPIO_PULL_UP,path);
	}
}

static bool sc96231_add_interrupt(aml_bytes*resources,acpi_dt_context*context,int node,const char*controller_path){
	uint16_t flags;
	int length;
	const uint32_t*cells=fdt_getprop(context->fdt,node,"interrupts",&length);
	const uint32_t*line=acpi_dt_gpio_cells(context->fdt,node,"rx-int",NULL);
	uint32_t pin,type;
	if(cells&&length==(int)(2*sizeof(uint32_t)))pin=fdt32_to_cpu(cells[0]),type=fdt32_to_cpu(cells[1]);
	/* The vendor binding names the line as a GPIO; the chip pulls it low. */
	else if(line)pin=fdt32_to_cpu(line[1]),type=SC96231_DT_IRQ_FALLING;
	else return false;
	if(pin>UINT16_MAX)return false;
	switch(type){
		case SC96231_DT_IRQ_RISING:flags=AML_RD_GPIO_INT_EDGE;break;
		case SC96231_DT_IRQ_BOTH:flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_BOTH;break;
		case SC96231_DT_IRQ_LOW:flags=AML_RD_GPIO_INT_ACTIVE_LOW;break;
		case SC96231_DT_IRQ_FALLING:
		default:flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_LOW;break;
	}
	aml_gen_rd_gpio_int(resources,(uint16_t)pin,flags,0,controller_path,NULL,0);
	return true;
}

static void sc96231_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources;
	const char*bus_path,*gpio_path=NULL,*boost_path=NULL,*dependencies[3];
	uint64_t address,speed;
	int length;
	const void*fdt=context->fdt;
	if(!claimed)return;
	int node=acpi_dt_next_compatible(fdt,-1,sc96231_compatible[0]);
	while(node>=0&&!acpi_dt_is_enabled(fdt,node))node=acpi_dt_next_compatible(fdt,node,sc96231_compatible[0]);
	if(node<0)return;
	int bus=acpi_dt_parent(fdt,node);
	bus_path=bus>=0?acpi_namespace_lookup(&context->namespace,bus):NULL;
	const uint32_t*parent_cell=fdt_getprop(fdt,node,"interrupt-parent",&length);
	if(!parent_cell&&(parent_cell=acpi_dt_gpio_cells(fdt,node,"rx-int",NULL)))length=(int)sizeof(uint32_t);
	int parent=parent_cell&&length==(int)sizeof(uint32_t)?acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(*parent_cell)):-1;
	gpio_path=parent>=0?acpi_namespace_lookup(&context->namespace,parent):NULL;
	if(!bus_path||!gpio_path||acpi_dt_get_integer(fdt,node,"reg",&address)||address>0x7f){
		acpi_dt_warn("%s cannot be described; skipped",fdt_get_name(fdt,node,NULL));
		return;
	}
	if(acpi_dt_get_integer(fdt,bus,"clock-frequency",&speed)||!speed)speed=SC96231_DEFAULT_SPEED;
	aml_bytes_init(&resources);
	aml_gen_rd_i2c(&resources,(uint16_t)address,(uint32_t)speed,bus_path);
	if(
		!sc96231_add_interrupt(&resources,context,node,gpio_path)||
		!sc96231_add_gpio(&resources,context,node,"reverse-txon-gpios",&gpio_path)||
		!sc96231_add_gpio(&resources,context,node,"reverse-boost-gpios",&boost_path)
	){
		acpi_dt_warn("%s GPIOs cannot be described; skipped",fdt_get_name(fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	(void)sc96231_add_gpio(&resources,context,node,"lp-nen-gpios",&boost_path);
	sc96231_add_halls(&resources,context,node);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",SC96231_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dependencies[0]=bus_path;
	dependencies[1]=gpio_path;
	dependencies[2]=DSDT_FIRMWARE_PATH;
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	aml_gen_current_resources(&device,&resources);
	aml_gen_device(scope,SC96231_DEVICE,&device);
	acpi_dt_info("%s is %s at 0x%llx on %s",SC96231_DEVICE,SC96231_HID,(unsigned long long)address,bus_path);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

const acpi_dt_driver acpi_dt_driver_sc96231={
	.name="sc96231",
	.compatible=sc96231_compatible,
	.end=sc96231_end,
};

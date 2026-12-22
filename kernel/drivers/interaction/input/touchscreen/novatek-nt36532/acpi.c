/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Novatek NT36532 and NT36536 SPI touchscreens (NTVT). */

#include<kernel/soc/qcom/acpi.h>
#include "acpi-gpio.h"
extern const driver_acpi_ops novatek_acpi;

#define NOVATEK_HID "CLFN0001"
#define NOVATEK_NT36536_HID "CLFN0009"
#define NOVATEK_WIDTH_METHOD "PWMM"
#define NOVATEK_HEIGHT_METHOD "PHMM"
#define NOVATEK_DEFAULT_SPEED 19200000
#define NOVATEK_BITS 8
#define NOVATEK_DT_IRQ_RISING 1
#define NOVATEK_DT_IRQ_FALLING 2
#define NOVATEK_DT_IRQ_BOTH 3
#define NOVATEK_DT_IRQ_LOW 8

static const char*const novatek_supplies[]={"vddio-supply"};

static const char*novatek_gpio_controller(
	acpi_dt_context*context,const uint32_t*cells,uint32_t*pin,uint32_t*flags
){
	int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[0]));
	if(controller<0)return NULL;
	*pin=fdt32_to_cpu(cells[1]);
	*flags=fdt32_to_cpu(cells[2]);
	if(*pin>UINT16_MAX)return NULL;
	return acpi_namespace_lookup(&context->namespace,controller);
}

static bool novatek_add_strap(aml_bytes*resources,acpi_dt_context*context,int node,const char**gpio_path){
	const uint32_t*cells=acpi_dt_gpio_cells(context->fdt,node,"lcd-id-gpios","novatek,lcd_id-gpio");
	uint32_t pin,flags;
	if(!cells||!(*gpio_path=novatek_gpio_controller(context,cells,&pin,&flags)))return false;
	aml_gen_rd_gpio_io(resources,(uint16_t)pin,(flags&1)!=0,*gpio_path);
	return true;
}

static bool novatek_add_interrupt_path(
	aml_bytes*resources,acpi_dt_context*context,int node,const char**gpio_path
){
	uint16_t acpi_flags;
	uint32_t pin,type;
	int length,parent_length;
	const uint32_t*parent,*cells;
	const uint32_t*line=acpi_dt_gpio_cells(context->fdt,node,"irq-gpios","novatek,irq-gpio");
	const char*controller_path;
	bool nt36536=acpi_dt_is_compatible(context->fdt,node,"novatek,nt36536-ts");
	if((cells=fdt_getprop(context->fdt,node,"interrupts-extended",&length))&&
		length==(int)(3*sizeof(uint32_t))){
		controller_path=novatek_gpio_controller(context,cells,&pin,&type);
	}else if(
		(parent=fdt_getprop(context->fdt,node,"interrupt-parent",&parent_length))&&
		parent_length==(int)sizeof(uint32_t)&&
		(cells=fdt_getprop(context->fdt,node,"interrupts",&length))&&
		length==(int)(2*sizeof(uint32_t))
	){
		int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(parent[0]));
		controller_path=controller>=0?acpi_namespace_lookup(&context->namespace,controller):NULL;
		pin=fdt32_to_cpu(cells[0]);
		type=fdt32_to_cpu(cells[1]);
		if(pin>UINT16_MAX)controller_path=NULL;
	}
	else if(line){
		controller_path=novatek_gpio_controller(context,line,&pin,&type);
		if(!controller_path||(*gpio_path&&strcmp(controller_path,*gpio_path)))return false;
		*gpio_path=controller_path;
		/* Both GPIO bindings carry trigger metadata that is not GPIO polarity.
		 * Match the native lifecycle: NT36536 falls, NT36532 rises. */
		acpi_flags=AML_RD_GPIO_INT_EDGE|(
			nt36536?AML_RD_GPIO_INT_ACTIVE_LOW:0);
		aml_gen_rd_gpio_int(resources,(uint16_t)pin,acpi_flags,0,controller_path,NULL,0);
		return true;
	}else return false;
	if(!controller_path||(*gpio_path&&strcmp(controller_path,*gpio_path))||pin>UINT16_MAX)return false;
	*gpio_path=controller_path;
	switch(type){
		case NOVATEK_DT_IRQ_RISING:acpi_flags=AML_RD_GPIO_INT_EDGE;break;
		case NOVATEK_DT_IRQ_FALLING:acpi_flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_LOW;break;
		case NOVATEK_DT_IRQ_BOTH:acpi_flags=AML_RD_GPIO_INT_EDGE|AML_RD_GPIO_INT_ACTIVE_BOTH;break;
		case NOVATEK_DT_IRQ_LOW:acpi_flags=AML_RD_GPIO_INT_ACTIVE_LOW;break;
		default:acpi_flags=0;break;
	}
	aml_gen_rd_gpio_int(resources,(uint16_t)pin,acpi_flags,0,controller_path,NULL,0);
	return true;
}

bool novatek_add_interrupt(aml_bytes*resources,acpi_dt_context*context,int node,const char*gpio_path){
	return novatek_add_interrupt_path(resources,context,node,&gpio_path);
}

static bool novatek_panel_dimension(const void*fdt,int panel,const char*name,const char*vendor,uint64_t*value){
	return (!acpi_dt_get_integer(fdt,panel,name,value)||!acpi_dt_get_integer(fdt,panel,vendor,value))&&*value;
}

static bool novatek_panel_size(const void*fdt,int node,uint64_t*width,uint64_t*height){
	int length;
	uint64_t first_width=0,first_height=0;
	const uint32_t*panels=fdt_getprop(fdt,node,"panel",&length);
	if(!panels||length<=0||length%(int)sizeof(uint32_t))return false;
	for(int i=0;i<length/(int)sizeof(uint32_t);i++){
		int panel=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(panels[i]));
		uint64_t panel_width=0,panel_height=0;
		if(panel<0||
			!novatek_panel_dimension(fdt,panel,"width-mm","qcom,mdss-pan-physical-width-dimension",&panel_width)||
			!novatek_panel_dimension(fdt,panel,"height-mm","qcom,mdss-pan-physical-height-dimension",&panel_height)||
			(i&&(panel_width!=first_width||panel_height!=first_height)))
			return false;
		first_width=panel_width,first_height=panel_height;
	}
	*width=first_width,*height=first_height;
	return true;
}

static void novatek_add_method(aml_bytes*device,const char*name,uint64_t value){
	aml_bytes body,result;
	aml_bytes_init(&body);
	aml_bytes_init(&result);
	aml_gen_integer(&result,value);
	aml_gen_return(&body,&result);
	aml_gen_method(device,name,0,false,&body);
	aml_bytes_free(&result);
	aml_bytes_free(&body);
}

static void novatek_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources;
	const char*bus_path,*gpio_path=NULL,*hid,*dependencies[4];
	uint64_t select,speed,width,height;
	const void*fdt=context->fdt;
	if(!claimed)return;
	int node=acpi_dt_next_owned(context,&novatek_acpi,-1);
	if(node<0)return;
	bool nt36536=acpi_dt_is_compatible(fdt,node,"novatek,nt36536-ts");
	hid=nt36536?NOVATEK_NT36536_HID:NOVATEK_HID;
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
	if((!nt36536&&!novatek_add_strap(&resources,context,node,&gpio_path))||
		!novatek_add_interrupt_path(&resources,context,node,&gpio_path)){
		acpi_dt_warn("%s lacks its %s",fdt_get_name(fdt,node,NULL),nt36536?"interrupt":"panel strap or interrupt");
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",hid);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dependencies[0]=bus_path;
	dependencies[1]=gpio_path;
	dependencies[2]=SPMI_REGISTER_READ_DEVICE;
	dependencies[3]=DSDT_FIRMWARE_PATH;
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	dsdt_add_supply_ready(&device,fdt,node,novatek_supplies,ARRAY_SIZE(novatek_supplies));
	aml_gen_current_resources(&device,&resources);
	if(nt36536&&novatek_panel_size(fdt,node,&width,&height)){
		novatek_add_method(&device,NOVATEK_WIDTH_METHOD,width);
		novatek_add_method(&device,NOVATEK_HEIGHT_METHOD,height);
	}else if(nt36536)
		acpi_dt_warn("%s has no single panel size; %s and %s are not published",fdt_get_name(fdt,node,NULL),
			NOVATEK_WIDTH_METHOD,NOVATEK_HEIGHT_METHOD);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,DSDT_NOVATEK_DEVICE,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,DSDT_NOVATEK_DEVICE);
	acpi_dt_info(
		"%s is %s on %s chip select %u at %u Hz",DSDT_NOVATEK_DEVICE,hid,bus_path,(unsigned)select,(unsigned)speed
	);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

const driver_acpi_ops novatek_acpi={
	.dt_order=ACPI_DT_NOVATEK,
	.dt_end=novatek_end,
};

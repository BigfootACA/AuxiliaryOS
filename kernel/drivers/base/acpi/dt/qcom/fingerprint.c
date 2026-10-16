/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Fingerprint sensor (FPNT): its interrupt and reset lines; the secure world owns the sensor. */

#include"../acpi-dt.h"
#include<stdio.h>

#define FINGERPRINT_HID "CLFN0004"
#define FINGERPRINT_VENDOR "XMFP"

static const char*const fingerprint_compatible[]={"xiaomi,xiaomi-fp","goodix,gf3656zs1",NULL};
static const char*const fingerprint_supplies[]={"vdd-supply"};

static bool fingerprint_state_has_pin(const void*fdt,int state,const char*pin_name){
	int length;
	const char*pins=fdt_getprop(fdt,state,"pins",&length);
	if(!pins)return false;
	for(int used=0;used<length;used+=(int)strlen(pins+used)+1)if(!strcmp(pins+used,pin_name))return true;
	return false;
}

static uint8_t fingerprint_state_pull(const void*fdt,int state){
	if(fdt_getprop(fdt,state,"bias-pull-down",NULL))return AML_RD_GPIO_PULL_DOWN;
	if(fdt_getprop(fdt,state,"bias-pull-up",NULL))return AML_RD_GPIO_PULL_UP;
	return 0;
}

/* The pull the default pinctrl state sets on the pin, by its "gpioN" name. */
static uint8_t fingerprint_pin_pull(const void*fdt,int node,uint32_t pin){
	char pin_name[16];
	int length,group;
	const uint32_t*states=fdt_getprop(fdt,node,"pinctrl-0",&length);
	if(!states||length<=0)return 0;
	snprintf(pin_name,sizeof(pin_name),"gpio%u",(unsigned)pin);
	for(size_t index=0;index<(size_t)length/sizeof(uint32_t);index++){
		int state=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(states[index]));
		if(state<0)continue;
		if(fingerprint_state_has_pin(fdt,state,pin_name))return fingerprint_state_pull(fdt,state);
		fdt_for_each_subnode(group,fdt,state)
			if(fingerprint_state_has_pin(fdt,group,pin_name))return fingerprint_state_pull(fdt,group);
	}
	return 0;
}

static bool fingerprint_add_gpio(
	aml_bytes*resources,acpi_dt_context*context,int node,const char*property,bool interrupt,const char**controller_path
){
	int length;
	const uint32_t*cells=fdt_getprop(context->fdt,node,property,&length);
	if(!cells||length!=(int)(3*sizeof(uint32_t)))return false;
	int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[0]));
	if(controller<0)return false;
	uint32_t pin=fdt32_to_cpu(cells[1]),flags=fdt32_to_cpu(cells[2]);
	if(pin>UINT16_MAX)return false;
	*controller_path=acpi_namespace_lookup(&context->namespace,controller);
	if(!*controller_path)return false;
	/* The sensor raises the line and the secure world clears it over a bus
	 * this side cannot see, so only the edge is ever observable here. */
	if(interrupt)aml_gen_rd_gpio_int(
		resources,(uint16_t)pin,(uint16_t)(AML_RD_GPIO_INT_EDGE|((flags&1)?AML_RD_GPIO_INT_ACTIVE_LOW:0)),
		fingerprint_pin_pull(context->fdt,node,pin),*controller_path,NULL,0
	);
	else aml_gen_rd_gpio_io(resources,(uint16_t)pin,(flags&1)!=0,*controller_path);
	return true;
}

static void fingerprint_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources;
	const char*irq_path=NULL,*reset_path=NULL,*dependencies[3],*vendor;
	int length;
	size_t count=0;
	const void*fdt=context->fdt;
	if(!claimed)return;
	for(size_t index=0;fingerprint_compatible[index]&&!count;index++)for(
		int node=fdt_node_offset_by_compatible(fdt,-1,fingerprint_compatible[index]);node>=0;
		node=fdt_node_offset_by_compatible(fdt,node,fingerprint_compatible[index])
	){
		if(!acpi_dt_is_enabled(fdt,node))continue;
		aml_bytes_init(&resources);
		if(
			!fingerprint_add_gpio(&resources,context,node,"irq-gpios",true,&irq_path)||
			!fingerprint_add_gpio(&resources,context,node,"reset-gpios",false,&reset_path)
		){
			acpi_dt_warn("%s has no interrupt or reset line; skipped",fdt_get_name(fdt,node,NULL));
			aml_bytes_free(&resources);
			continue;
		}
		aml_bytes_init(&device);
		aml_gen_name_string8(&device,"_HID",FINGERPRINT_HID);
		aml_gen_name_integer(&device,"_UID",count);
		aml_gen_name_integer(&device,"_STA",0x0f);
		dependencies[0]=irq_path;
		dependencies[1]=reset_path;
		dependencies[2]=DSDT_FIRMWARE_PATH;
		dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
		aml_gen_current_resources(&device,&resources);
		dsdt_add_supply_ready(&device,fdt,node,fingerprint_supplies,ARRAY_SIZE(fingerprint_supplies));
		vendor=fdt_getprop(fdt,node,"xiaomi,vendor-name",&length);
		if(vendor&&length>1&&!vendor[length-1])aml_gen_name_string8(&device,FINGERPRINT_VENDOR,vendor);
		aml_gen_device(scope,DSDT_FINGERPRINT_DEVICE,&device);
		acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,DSDT_FINGERPRINT_DEVICE);
		acpi_dt_info("%s is %s on %s, reset on %s",DSDT_FINGERPRINT_DEVICE,FINGERPRINT_HID,irq_path,reset_path);
		aml_bytes_free(&device);
		aml_bytes_free(&resources);
		count++;
		break;
	}
}

const acpi_dt_driver acpi_dt_driver_fingerprint={
	.name="fingerprint",
	.compatible=fingerprint_compatible,
	.end=fingerprint_end,
};

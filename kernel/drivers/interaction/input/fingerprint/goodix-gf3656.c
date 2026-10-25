/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Fingerprint sensor (FPNT): its interrupt and reset lines; the secure world owns the sensor. */

#include<kernel/soc/qcom/acpi.h>
#ifndef ACPI_DT_HOST
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#endif
#include<stdio.h>
#include<stdlib.h>

#define FINGERPRINT_HID "CLFN0004"
#define FINGERPRINT_VENDOR "XMFP"

static of_match fingerprint_matches[]={
	{"xiaomi,xiaomi-fp",NULL},{"goodix,gf3656zs1",NULL},{NULL,NULL},
};
static const driver_acpi_ops fingerprint_acpi;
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

/*
 * The pull the first pinctrl state naming the pin sets on it, by its "gpioN"
 * name; a vendor binding gives the interrupt line a state of its own.
 */
static uint8_t fingerprint_pin_pull(const void*fdt,int node,uint32_t pin){
	char pin_name[16],property[24];
	int length,group;
	const uint32_t*states;
	snprintf(pin_name,sizeof(pin_name),"gpio%u",(unsigned)pin);
	for(int slot=0;snprintf(property,sizeof(property),"pinctrl-%d",slot),(states=fdt_getprop(fdt,node,property,&length));slot++)
		for(size_t index=0;index<(size_t)length/sizeof(uint32_t);index++){
			int state=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(states[index]));
			bool named=false;
			uint8_t pull;
			if(state<0)continue;
			if(fingerprint_state_has_pin(fdt,state,pin_name))return fingerprint_state_pull(fdt,state);
			/* The mux and the config of one state are separate groups naming the same pin. */
			fdt_for_each_subnode(group,fdt,state){
				if(!fingerprint_state_has_pin(fdt,group,pin_name))continue;
				if((pull=fingerprint_state_pull(fdt,group)))return pull;
				named=true;
			}
			if(named)return 0;
		}
	return 0;
}

/* The pin a named pinctrl state drives, by its "gpioN" name, with the TLMM it sits in. */
static bool fingerprint_state_pin(const void*fdt,int node,const char*state_name,int*controller,uint32_t*pin){
	char property[24];
	int index=fdt_stringlist_search(fdt,node,"pinctrl-names",state_name),length,state,group;
	const uint32_t*states;
	const char*pins;
	if(index<0)return false;
	snprintf(property,sizeof(property),"pinctrl-%d",index);
	states=fdt_getprop(fdt,node,property,&length);
	if(!states||length!=(int)sizeof(uint32_t)||(state=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(states[0])))<0)return false;
	pins=fdt_getprop(fdt,state,"pins",&length);
	fdt_for_each_subnode(group,fdt,state)if(!pins)pins=fdt_getprop(fdt,group,"pins",&length);
	if(!pins||strncmp(pins,"gpio",4))return false;
	*pin=(uint32_t)strtoul(pins+4,NULL,10);
	for(*controller=acpi_dt_parent(fdt,state);*controller>=0;*controller=acpi_dt_parent(fdt,*controller))
		if(fdt_getprop(fdt,*controller,"gpio-controller",NULL))return true;
	return false;
}

static bool fingerprint_add_gpio(
	aml_bytes*resources,acpi_dt_context*context,int node,const char*property,bool interrupt,const char**controller_path
){
	int length,controller;
	uint32_t pin,flags=0;
	const uint32_t*cells=acpi_dt_getprop(context->fdt,node,property,&length);
	if(cells&&length==(int)(3*sizeof(uint32_t))){
		controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[0]));
		pin=fdt32_to_cpu(cells[1]),flags=fdt32_to_cpu(cells[2]);
	/* The vendor binding drives reset through two pinctrl states instead of a GPIO. */
	}else if(interrupt||!fingerprint_state_pin(context->fdt,node,"reset_low",&controller,&pin))return false;
	if(controller<0||pin>UINT16_MAX)return false;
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
	for(size_t index=0;fingerprint_matches[index].compatible&&!count;index++)for(
		int node=acpi_dt_next_owned(context,&fingerprint_acpi,-1);node>=0;
		node=acpi_dt_next_owned(context,&fingerprint_acpi,node)
	){
		if(fdt_node_check_compatible(fdt,node,fingerprint_matches[index].compatible))continue;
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
		vendor=acpi_dt_getprop(fdt,node,"xiaomi,vendor-name",&length);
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

static const driver_acpi_ops fingerprint_acpi={
	.dt_order=ACPI_DT_FINGERPRINT,
	.dt_end=fingerprint_end,
};

ACPI_DRIVER_HOST(fingerprint_acpi,fingerprint_matches,true);
#ifndef ACPI_DT_HOST
static driver fingerprint_driver={
	.id="goodix-gf3656",
	.name="Goodix fingerprint sensor",
	.of=fingerprint_matches,
	.acpi=&fingerprint_acpi,
	.features={.describe_only=true},
};
REGISTER_DRIVER(fingerprint_driver);
#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Awinic AW882xx and AW883xx speaker amplifiers, described together as one device (AWPA). */

#include<kernel/soc/qcom/acpi.h>
#ifndef ACPI_DT_HOST
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#endif

#define AW882XX_HID "CLFN000A"
/* These run an algorithm on the chip and need another driver. */
#define AW883XX_HID "CLFN0010"
#define AW883XX_COMPATIBLE "awinic,aw883xx_smartpa"
#define AW882XX_DEVICE "AWPA"
#define AW882XX_MAX_AMPS 4
#define AW882XX_DEFAULT_SPEED 400000
#define AW882XX_CHANNEL_METHOD "CHNL"
#define AW882XX_CHANNEL_BITS 2
#define AW882XX_CHANNEL_MAX 3
#define AW882XX_MAX_DEPENDENCIES (2*AW882XX_MAX_AMPS+1)

static const driver_acpi_ops aw882xx_acpi;

static void aw882xx_depend(const char**dependencies,size_t*count,const char*path){
	for(size_t i=0;i<*count;i++)if(!strcmp(dependencies[i],path))return;
	dependencies[(*count)++]=path;
}

static bool aw882xx_add_reset(aml_bytes*resources,acpi_dt_context*context,int node,const char**controller_path){
	const uint32_t*cells=acpi_dt_gpio_cells(context->fdt,node,"reset-gpios",NULL);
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

static bool aw882xx_add_amplifier(
	aml_bytes*resources,aml_bytes*gpios,acpi_dt_context*context,int node,const char**dependencies,size_t*depends,
	uint32_t*channels,size_t index
){
	const char*bus_path,*gpio_path;
	uint64_t address,speed,channel;
	const void*fdt=context->fdt;
	const char*name=fdt_get_name(fdt,node,NULL);
	int bus=acpi_dt_parent(fdt,node);
	bus_path=bus>=0?acpi_namespace_lookup(&context->namespace,bus):NULL;
	if(!bus_path||acpi_dt_get_integer(fdt,node,"reg",&address)||address>0x7f){
		acpi_dt_warn("%s has no published I2C bus",name);
		return false;
	}
	if(!aw882xx_add_reset(gpios,context,node,&gpio_path)){
		acpi_dt_warn("%s has no usable reset GPIO",name);
		return false;
	}
	if(acpi_dt_get_integer(fdt,node,"sound-channel",&channel)||channel>AW882XX_CHANNEL_MAX){
		acpi_dt_warn("%s has no 2-bit sound-channel",name);
		return false;
	}
	if(acpi_dt_get_integer(fdt,bus,"clock-frequency",&speed)||!speed||speed>UINT32_MAX)speed=AW882XX_DEFAULT_SPEED;
	aml_gen_rd_i2c(resources,(uint16_t)address,(uint32_t)speed,bus_path);
	*channels|=(uint32_t)channel<<(index*AW882XX_CHANNEL_BITS);
	aw882xx_depend(dependencies,depends,bus_path);
	aw882xx_depend(dependencies,depends,gpio_path);
	acpi_dt_info(
		"amplifier %u at 0x%llx on %s, channel %llu",(unsigned)index,(unsigned long long)address,bus_path,
		(unsigned long long)channel
	);
	return true;
}

static void aw882xx_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources,gpios;
	const char*dependencies[AW882XX_MAX_DEPENDENCIES],*hid=NULL;
	uint32_t channels=0;
	size_t count=0,depends=0;
	bool complete=true;
	const void*fdt=context->fdt;
	if(!claimed)return;
	aml_bytes_init(&resources);
	aml_bytes_init(&gpios);
	for(
		int node=acpi_dt_next_owned(context,&aw882xx_acpi,-1);node>=0&&complete;
		node=acpi_dt_next_owned(context,&aw882xx_acpi,node)
	){
		if(!acpi_dt_is_enabled(fdt,node))continue;
		const char*family=acpi_dt_is_compatible(fdt,node,AW883XX_COMPATIBLE)?AW883XX_HID:AW882XX_HID;
		if(!hid)hid=family;
		if(strcmp(hid,family)){
			acpi_dt_warn("%s is of another amplifier family than the ones before it",fdt_get_name(fdt,node,NULL));
			complete=false;
		}else if(count>=AW882XX_MAX_AMPS){
			acpi_dt_warn("%s is past the %u amplifiers %s holds",fdt_get_name(fdt,node,NULL),AW882XX_MAX_AMPS,
				AW882XX_CHANNEL_METHOD);
			complete=false;
		}else complete=aw882xx_add_amplifier(&resources,&gpios,context,node,dependencies,&depends,&channels,count++);
	}
	if(!complete||!count){
		if(!complete)acpi_dt_warn("%s is not published",AW882XX_DEVICE);
		aml_bytes_free(&gpios);
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_append_bytes(&resources,&gpios);
	aml_bytes_free(&gpios);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",hid);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	aw882xx_depend(dependencies,&depends,DSDT_FIRMWARE_PATH);
	dsdt_add_dependencies(&device,dependencies,depends);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_integer_method(&device,AW882XX_CHANNEL_METHOD,channels);
	aml_gen_device(scope,AW882XX_DEVICE,&device);
	acpi_dt_info(
		"%s is %s with %u amplifiers, channels 0x%x",AW882XX_DEVICE,hid,(unsigned)count,(unsigned)channels
	);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static const driver_acpi_ops aw882xx_acpi={
	.dt_order=ACPI_DT_AW882XX,
	.dt_end=aw882xx_end,
};

static of_match aw882xx_matches[]={
	{"awinic,aw882xx_smartpa",NULL},{AW883XX_COMPATIBLE,NULL},{NULL,NULL},
};

ACPI_DRIVER_HOST(aw882xx_acpi,aw882xx_matches,true);
#ifndef ACPI_DT_HOST
static driver aw882xx_driver={
	.id="awinic-aw882xx",
	.name="Awinic AW882xx Speaker Amplifiers",
	.of=aw882xx_matches,
	.acpi=&aw882xx_acpi,
	.features={.describe_only=true},
};
REGISTER_DRIVER(aw882xx_driver);
#endif

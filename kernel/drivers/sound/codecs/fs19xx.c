/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* FourSemi FS19xx speaker amplifiers, described together as one device (SPKA). */

#include<kernel/soc/qcom/acpi.h>
#ifndef ACPI_DT_HOST
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#endif

#define FS19XX_HID "CLFN0003"
#define FS19XX_DEVICE "SPKA"
#define FS19XX_MAX_AMPS 4
#define FS19XX_DEFAULT_SPEED 400000
#define FS19XX_CHANNEL_METHOD "CHNL"
#define FS19XX_CHANNEL_BITS 2
#define FS19XX_CHANNEL_MONO 3

static const driver_acpi_ops fs19xx_acpi;

static bool fs19xx_add_reset(aml_bytes*resources,acpi_dt_context*context,int node,const char**controller_path){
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

static void fs19xx_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources,gpios,body,value;
	const char*bus_path=NULL,*gpio_path=NULL,*dependencies[3];
	uint64_t address,speed,channel;
	uint32_t channels=0;
	size_t count=0;
	const void*fdt=context->fdt;
	if(!claimed)return;
	aml_bytes_init(&resources);
	aml_bytes_init(&gpios);
	for(
		int node=acpi_dt_next_owned(context,&fs19xx_acpi,-1);node>=0;
		node=acpi_dt_next_owned(context,&fs19xx_acpi,node)
	){
		if(!acpi_dt_is_enabled(fdt,node))continue;
		if(count>=FS19XX_MAX_AMPS)break;
		int bus=acpi_dt_parent(fdt,node);
		bus_path=bus>=0?acpi_namespace_lookup(&context->namespace,bus):NULL;
		if(
			!bus_path||acpi_dt_get_integer(fdt,node,"reg",&address)||address>0x7f||
			!fs19xx_add_reset(&gpios,context,node,&gpio_path)
		){
			acpi_dt_warn("%s cannot be described; skipped",fdt_get_name(fdt,node,NULL));
			continue;
		}
		if(acpi_dt_get_integer(fdt,bus,"clock-frequency",&speed)||!speed)speed=FS19XX_DEFAULT_SPEED;
		if(acpi_dt_get_integer(fdt,node,"foursemi,i2s-channel",&channel)||!channel||channel>FS19XX_CHANNEL_MONO)
			channel=FS19XX_CHANNEL_MONO;
		aml_gen_rd_i2c(&resources,(uint16_t)address,(uint32_t)speed,bus_path);
		channels|=(uint32_t)channel<<(count*FS19XX_CHANNEL_BITS);
		acpi_dt_info(
			"amplifier %u at 0x%llx on %s, channel %llu",(unsigned)count,(unsigned long long)address,bus_path,
			(unsigned long long)channel
		);
		count++;
	}
	if(!count){
		aml_bytes_free(&gpios);
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_append_bytes(&resources,&gpios);
	aml_bytes_free(&gpios);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",FS19XX_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	/* The last described amplifier's bus and reset controller stand for all of them. */
	dependencies[0]=bus_path;
	dependencies[1]=gpio_path;
	dependencies[2]=DSDT_FIRMWARE_PATH;
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	aml_gen_current_resources(&device,&resources);
	aml_bytes_init(&body);
	aml_bytes_init(&value);
	aml_gen_integer(&value,channels);
	aml_gen_return(&body,&value);
	aml_gen_method(&device,FS19XX_CHANNEL_METHOD,0,false,&body);
	aml_bytes_free(&value);
	aml_bytes_free(&body);
	aml_gen_device(scope,FS19XX_DEVICE,&device);
	acpi_dt_info(
		"%s is %s with %u amplifiers, channels 0x%x",FS19XX_DEVICE,FS19XX_HID,(unsigned)count,(unsigned)channels
	);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static const driver_acpi_ops fs19xx_acpi={
	.dt_order=ACPI_DT_FS19XX,
	.dt_end=fs19xx_end,
};

static of_match fs19xx_matches[]={
	{"foursemi,fs19xx",NULL},{"foursemi,fs16xx",NULL},{NULL,NULL},
};

ACPI_DRIVER_HOST(fs19xx_acpi,fs19xx_matches,true);
#ifndef ACPI_DT_HOST
static driver fs19xx_driver={
	.id="fs19xx",
	.name="FourSemi FS19xx amplifier",
	.of=fs19xx_matches,
	.acpi=&fs19xx_acpi,
	.features={.describe_only=true},
};
REGISTER_DRIVER(fs19xx_driver);
#endif

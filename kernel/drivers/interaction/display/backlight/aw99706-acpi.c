/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Awinic AW99706 backlight (BKLA). */

#include<kernel/soc/qcom/acpi.h>
#ifndef ACPI_DT_HOST
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#endif

#define AW99706_HID "CLFN0008"
#define AW99706_DEVICE "BKLA"
#define AW99706_DEFAULT_SPEED 400000

extern const driver_acpi_ops aw99706_acpi;

static bool aw99706_add(aml_bytes*scope,acpi_dt_context*context,int node){
	aml_bytes device,resources;
	uint64_t address,speed;
	const char*dependencies[1];
	const void*fdt=context->fdt;
	int bus=acpi_dt_parent(fdt,node);
	const char*bus_path=bus>=0?acpi_namespace_lookup(&context->namespace,bus):NULL;
	if(!bus_path||acpi_dt_get_integer(fdt,node,"reg",&address)||address>0x7f){
		acpi_dt_warn("%s has no published I2C bus",fdt_get_name(fdt,node,NULL));
		return false;
	}
	if(acpi_dt_get_integer(fdt,bus,"clock-frequency",&speed)||!speed||speed>UINT32_MAX)speed=AW99706_DEFAULT_SPEED;
	aml_bytes_init(&resources);
	aml_gen_rd_i2c(&resources,(uint16_t)address,(uint32_t)speed,bus_path);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",AW99706_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dependencies[0]=bus_path;
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,AW99706_DEVICE,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,AW99706_DEVICE);
	acpi_dt_info("%s is %s on %s at 0x%02x",AW99706_DEVICE,AW99706_HID,bus_path,(unsigned)address);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
	return true;
}

static void aw99706_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	bool published=false;
	if(!claimed)return;
	for(int node=acpi_dt_next_owned(context,&aw99706_acpi,-1);node>=0;node=acpi_dt_next_owned(context,&aw99706_acpi,node)){
		if(context->services.absent&&context->services.absent(context->services.context,node))continue;
		if(published)
			acpi_dt_warn("%s is a second %s; not published",fdt_get_name(context->fdt,node,NULL),AW99706_HID);
		else published=aw99706_add(scope,context,node);
	}
}

const driver_acpi_ops aw99706_acpi={
	.dt_order=ACPI_DT_AW99706,
	.dt_end=aw99706_end,
};

static of_match aw99706_matches[]={
	{"awinic,aw99706",NULL},{NULL,NULL},
};

ACPI_DRIVER_HOST(aw99706_acpi,aw99706_matches,true);
#ifndef ACPI_DT_HOST
static driver aw99706_driver={
	.id="awinic-aw99706",
	.name="Awinic AW99706 Backlight",
	.of=aw99706_matches,
	.acpi=&aw99706_acpi,
	.features={.describe_only=true},
};
REGISTER_DRIVER(aw99706_driver);
#endif

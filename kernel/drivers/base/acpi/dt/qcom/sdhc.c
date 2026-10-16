/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SDHCI controllers (SDCn). */

#include"../acpi-dt.h"

/*
 * A soldered card and a card slot are different devices to the bus driver:
 * naming the embedded one for a slot leaves it waiting on a card that cannot
 * arrive.
 */
#define SDHC_HID_EMBEDDED "QCOM24BF"
#define SDHC_HID_SLOT "QCOM2466"
#define SDHC_DEVICE_NAME "EMMC"
#define SDHC_DEVICE_ADDR 0x08
#define SDHC_STA_PRESENT 0x0f
#define SDHC_PEP_PATH "\\_SB.PEP0"

/* Only a soldered card is a device of its own; the bus driver finds a slot's. */
static bool sdhc_has_fixed_card(const void*fdt,int node){
	if(fdt_getprop(fdt,node,"no-mmc",NULL))return false;
	return fdt_getprop(fdt,node,"non-removable",NULL)!=NULL;
}

static void sdhc_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,embedded,resources;
	char name[5];
	aml_bytes_init(&resources);
	if(dsdt_add_dt_resources(&resources,context->fdt,node)){
		acpi_dt_error("%s cannot be described; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	if(!dsdt_device_name(name,"SDC","SD",index)){
		aml_bytes_free(&resources);
		return;
	}
	bool fixed=sdhc_has_fixed_card(context->fdt,node);
	const char*hid=fixed?SDHC_HID_EMBEDDED:SDHC_HID_SLOT;
	aml_bytes_init(&embedded);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",hid);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",index);
	dsdt_add_coherency(&device,context->fdt,node);
	aml_gen_name_integer(&device,"_STA",SDHC_STA_PRESENT);
	dsdt_add_dependency(&device,SDHC_PEP_PATH);
	aml_gen_current_resources(&device,&resources);
	if(fixed){
		aml_gen_name_integer(&embedded,"_ADR",SDHC_DEVICE_ADDR);
		aml_gen_name_integer(&embedded,"_RMV",0);
		aml_gen_device(&device,SDHC_DEVICE_NAME,&embedded);
	}
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	acpi_dt_info("%s is %s, %s card (%s)",name,hid,fixed?"a soldered":"a removable",fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&embedded);
	aml_bytes_free(&resources);
}

static const char*const sdhc_compatible[]={"sdhci-msm",NULL};

const acpi_dt_driver acpi_dt_driver_sdhc={
	.name="SDHC",
	.compatible=sdhc_compatible,
	.add=sdhc_add,
};

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Last-level cache controller (LLC0). */

#include"../acpi-dt.h"

#define LLCC_DEVICE_NAME "LLC0"
#define LLCC_HID "QCOMF11B"
#define LLCC_STA_PRESENT 0x0f

static void llcc_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	if(index)return;
	aml_bytes_init(&resources);
	if(dsdt_add_dt_resources(&resources,context->fdt,node)){
		acpi_dt_warn("%s has no register window; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",LLCC_HID);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",LLCC_STA_PRESENT);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,LLCC_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (%s)",LLCC_DEVICE_NAME,LLCC_HID,fdt_get_name(context->fdt,node,NULL));
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,LLCC_DEVICE_NAME);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static const char*const llcc_compatible[]={"qcom,sm8750-llcc",NULL};

const acpi_dt_driver acpi_dt_driver_llcc={
	.name="LLCC",
	.compatible=llcc_compatible,
	.add=llcc_add,
};

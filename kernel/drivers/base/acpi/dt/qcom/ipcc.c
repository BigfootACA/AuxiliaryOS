/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Inter-processor communication controller (IPCC). */

#include"../acpi-dt.h"

#define IPCC_DEVICE_NAME "IPCC"
#define IPCC_HID "QCOMF103"
#define IPCC_STA_PRESENT 0x0f

static void ipcc_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	if(index)return;
	aml_bytes_init(&resources);
	dsdt_add_dt_resources(&resources,context->fdt,node);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",IPCC_HID);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",IPCC_STA_PRESENT);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,IPCC_DEVICE_NAME,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,IPCC_DEVICE_NAME);
	acpi_dt_info("%s is %s (%s)",IPCC_DEVICE_NAME,IPCC_HID,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static const char*const ipcc_compatible[]={"qcom,ipcc",NULL};

const acpi_dt_driver acpi_dt_driver_ipcc={
	.name="IPCC",
	.compatible=ipcc_compatible,
	.add=ipcc_add,
};

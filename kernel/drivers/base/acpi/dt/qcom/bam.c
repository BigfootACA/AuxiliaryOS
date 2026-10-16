/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* BAM DMA engine of the crypto block (BAM1). */

#include"../acpi-dt.h"

#define BAM_DEVICE_NAME "BAM1"
#define BAM_HID "QCOMF180"
#define BAM_UID 1
#define BAM_STA_PRESENT 0x0f

static void bam_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	if(index)return;
	aml_bytes_init(&resources);
	if(dsdt_add_dt_resources(&resources,context->fdt,node)){
		acpi_dt_warn("%s has no register window; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",BAM_HID);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",BAM_UID);
	aml_gen_name_integer(&device,"_CCA",0);
	aml_gen_name_integer(&device,"_STA",BAM_STA_PRESENT);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,BAM_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (%s)",BAM_DEVICE_NAME,BAM_HID,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static const char*const bam_compatible[]={"qcom,bam-v1.7.0",NULL};

const acpi_dt_driver acpi_dt_driver_bam={
	.name="BAM",
	.compatible=bam_compatible,
	.add=bam_add,
};

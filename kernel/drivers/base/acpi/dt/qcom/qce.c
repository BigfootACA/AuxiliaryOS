/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Crypto engine (QCE0). */

#include"../acpi-dt.h"

#define QCE_DEVICE_NAME "QCE0"
#define QCE_HID "QCOMF170"
#define QCE_STA_PRESENT 0x0f
#define QCE_PEP_PATH "\\_SB.PEP0"
#define QCE_VENDOR_COMPATIBLE "qcom,qcedev"
#define QCE_VENDOR_WINDOW "crypto-base"

/* The vendor binding folds the BAM's window and interrupt into the engine's node; they belong to BAM1. */
static int qce_add_resources(aml_bytes*resources,const void*fdt,int node){
	uint64_t base,size;
	if(fdt_node_check_compatible(fdt,node,QCE_VENDOR_COMPATIBLE))return dsdt_add_dt_resources(resources,fdt,node);
	if(acpi_dt_get_reg_by_name(fdt,node,QCE_VENDOR_WINDOW,&base,&size)||base+size>UINT32_MAX)return ENOENT;
	aml_gen_rd_memory32_fixed(resources,true,(uint32_t)base,(uint32_t)size);
	return 0;
}

static void qce_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	if(index)return;
	aml_bytes_init(&resources);
	if(qce_add_resources(&resources,context->fdt,node)){
		acpi_dt_warn("%s has no register window; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",QCE_HID);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",QCE_STA_PRESENT);
	dsdt_add_dependency(&device,QCE_PEP_PATH);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,QCE_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (%s)",QCE_DEVICE_NAME,QCE_HID,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static const char*const qce_compatible[]={"qcom,qce",NULL};

const acpi_dt_driver acpi_dt_driver_qce={
	.name="QCE",
	.compatible=qce_compatible,
	.add=qce_add,
};

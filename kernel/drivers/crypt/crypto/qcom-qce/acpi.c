/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Crypto engine (QCE0). */

#include<kernel/firmware/acpi-dt.h>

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

static size_t qce_count;

static void qce_begin(aml_bytes*scope,acpi_dt_context*context){
	qce_count=0;
}

static void qce_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	if((!acpi_dt_is_compatible(context->fdt,node,"qcom,qce")&&
		!acpi_dt_is_compatible(context->fdt,node,QCE_VENDOR_COMPATIBLE))||qce_count++)return;
	aml_bytes_init(&resources);
	if(qce_add_resources(&resources,context->fdt,node)){
		acpi_dt_warn("%s has no register window; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(context->fdt,QCE_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",QCE_STA_PRESENT);
	dsdt_add_dependency(&device,QCE_PEP_PATH);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,QCE_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (%s)",QCE_DEVICE_NAME,dsdt_soc_hid(context->fdt,QCE_HID).text,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

const driver_acpi_ops qcom_qce_acpi={
	.dt_order=ACPI_DT_QCE,
	.dt_begin=qce_begin,
	.dt_describe=qce_add,
};

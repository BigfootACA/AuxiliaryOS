/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* BAM DMA engine of the crypto block (BAM1). */

#include<kernel/firmware/acpi-dt.h>

#define BAM_DEVICE_NAME "BAM1"
#define BAM_HID "QCOMF180"
#define BAM_UID 1
#define BAM_STA_PRESENT 0x0f
#define BAM_CRYPTO_COMPATIBLE "qcom,qce"
#define BAM_VENDOR_CRYPTO "qcom,qcedev"
#define BAM_VENDOR_WINDOW "crypto-bam-base"

static int bam_crypto;

static void bam_begin(aml_bytes*scope,acpi_dt_context*context){
	bam_crypto=-1;
}

/* Whether the crypto engine names @node in its dmas. */
static bool bam_serves_crypto(const void*fdt,int node){
	uint32_t phandle=fdt_get_phandle(fdt,node);
	int engine,length;
	for(engine=acpi_dt_next_compatible(fdt,-1,BAM_CRYPTO_COMPATIBLE);engine>=0;engine=acpi_dt_next_compatible(fdt,engine,BAM_CRYPTO_COMPATIBLE)){
		const uint32_t*dmas=fdt_getprop(fdt,engine,"dmas",&length);
		if(dmas&&phandle&&length>=(int)sizeof(*dmas)&&fdt32_to_cpu(dmas[0])==phandle)return true;
	}
	return false;
}

static void bam_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(bam_crypto<0&&bam_serves_crypto(context->fdt,node))bam_crypto=node;
}

static void bam_publish(aml_bytes*scope,acpi_dt_context*context,int node,const aml_bytes*resources){
	aml_bytes device;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(context->fdt,BAM_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",BAM_UID);
	aml_gen_name_integer(&device,"_CCA",0);
	aml_gen_name_integer(&device,"_STA",BAM_STA_PRESENT);
	aml_gen_current_resources(&device,resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,BAM_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (%s)",BAM_DEVICE_NAME,dsdt_soc_hid(context->fdt,BAM_HID).text,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
}

/* The vendor binding gives the crypto BAM no node of its own: its window and interrupt sit on the engine. */
static int bam_vendor_resources(aml_bytes*resources,const void*fdt,int*node){
	uint64_t base,size;
	uint32_t gsi;
	*node=acpi_dt_next_compatible(fdt,-1,BAM_VENDOR_CRYPTO);
	if(*node<0||!acpi_dt_is_enabled(fdt,*node))return ENOENT;
	if(acpi_dt_get_reg_by_name(fdt,*node,BAM_VENDOR_WINDOW,&base,&size)||base+size>UINT32_MAX)return ENOENT;
	if(acpi_dt_get_interrupt(fdt,*node,0,&gsi,NULL))return ENOENT;
	aml_gen_rd_memory32_fixed(resources,true,(uint32_t)base,(uint32_t)size);
	aml_gen_rd_interrupt(resources,AML_RD_INT_CONSUMER,&gsi,1);
	return 0;
}

/* Another BAM, such as one a remote processor drives, is not the crypto engine's. */
static void bam_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes resources;
	int node=bam_crypto,error;
	aml_bytes_init(&resources);
	if(node>=0)error=dsdt_add_dt_resources(&resources,context->fdt,node);
	else error=bam_vendor_resources(&resources,context->fdt,&node);
	if(!error)bam_publish(scope,context,node,&resources);
	else if(node>=0)acpi_dt_warn("%s has no register window; not published",fdt_get_name(context->fdt,node,NULL));
	else if(claimed)acpi_dt_info("no BAM serves the crypto engine; %s not published",BAM_DEVICE_NAME);
	aml_bytes_free(&resources);
}


const driver_acpi_ops qcom_bam_acpi={
	.dt_order=ACPI_DT_BAM,
	.dt_begin=bam_begin,
	.dt_describe=bam_add,
	.dt_end=bam_end,
};

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Last-level cache controller (LLC0). */

#include<kernel/firmware/acpi-dt.h>
#ifndef ACPI_DT_HOST
#include<kernel/soc/qcom/llcc.h>

static int system_cache(void*context,uint64_t*bytes,unsigned*ways){
	(void)context;
	return qcom_llcc_system_cache(bytes,ways);
}

static void llcc_services(acpi_dt_services*services){
	services->system_cache=system_cache;
}
#endif

#define LLCC_DEVICE_NAME "LLC0"
#define LLCC_HID "QCOMF11B"
#define LLCC_STA_PRESENT 0x0f

static void llcc_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	if(!acpi_dt_is_compatible(context->fdt,node,"qcom,sm8750-llcc")&&
	   !acpi_dt_is_compatible(context->fdt,node,"qcom,eliza-llcc"))return;
	if(index)return;
	aml_bytes_init(&resources);
	if(dsdt_add_dt_resources(&resources,context->fdt,node)){
		acpi_dt_warn("%s has no register window; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(context->fdt,LLCC_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",LLCC_STA_PRESENT);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,LLCC_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (%s)",LLCC_DEVICE_NAME,dsdt_soc_hid(context->fdt,LLCC_HID).text,fdt_get_name(context->fdt,node,NULL));
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,LLCC_DEVICE_NAME);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}


const driver_acpi_ops qcom_llcc_acpi={
	.dt_order=ACPI_DT_LLCC,
	#ifndef ACPI_DT_HOST
	.dt_services=llcc_services,
	#endif
	.dt_describe=llcc_add,
};

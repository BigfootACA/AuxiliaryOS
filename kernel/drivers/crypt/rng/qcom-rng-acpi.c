/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* True random number generator (QRNG). */

#include<kernel/firmware/acpi-dt.h>

#define RNG_DEVICE_NAME "QRNG"
#define RNG_HID "QCOMF172"
#define RNG_STA_PRESENT 0x0f
#define RNG_PEP_PATH "\\_SB.PEP0"

static size_t rng_count;

static void rng_begin(aml_bytes*scope,acpi_dt_context*context){
	rng_count=0;
}

static void rng_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	if(!acpi_dt_is_compatible(context->fdt,node,"qcom,trng")||rng_count++)return;
	aml_bytes_init(&resources);
	if(dsdt_add_dt_resources(&resources,context->fdt,node)){
		acpi_dt_warn("%s has no register window; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(context->fdt,RNG_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",RNG_STA_PRESENT);
	dsdt_add_dependency(&device,RNG_PEP_PATH);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,RNG_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (%s)",RNG_DEVICE_NAME,dsdt_soc_hid(context->fdt,RNG_HID).text,fdt_get_name(context->fdt,node,NULL));
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,RNG_DEVICE_NAME);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}


const driver_acpi_ops qcom_rng_acpi={
	.dt_order=ACPI_DT_RNG,
	.dt_begin=rng_begin,
	.dt_describe=rng_add,
};

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* True random number generator (QRNG). */

#include"../acpi-dt.h"

#define RNG_DEVICE_NAME "QRNG"
#define RNG_HID "QCOMF172"
#define RNG_STA_PRESENT 0x0f
#define RNG_PEP_PATH "\\_SB.PEP0"

static void rng_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	if(index)return;
	aml_bytes_init(&resources);
	if(dsdt_add_dt_resources(&resources,context->fdt,node)){
		acpi_dt_warn("%s has no register window; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",RNG_HID);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",RNG_STA_PRESENT);
	dsdt_add_dependency(&device,RNG_PEP_PATH);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,RNG_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (%s)",RNG_DEVICE_NAME,RNG_HID,fdt_get_name(context->fdt,node,NULL));
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,RNG_DEVICE_NAME);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static const char*const rng_compatible[]={"qcom,trng",NULL};

const acpi_dt_driver acpi_dt_driver_rng={
	.name="RNG",
	.compatible=rng_compatible,
	.add=rng_add,
};

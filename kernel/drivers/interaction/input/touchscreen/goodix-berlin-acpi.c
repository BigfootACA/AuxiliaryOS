/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Goodix Berlin-D SPI touchscreen (GDIX9916). */

#include<kernel/soc/qcom/acpi.h>
extern const driver_acpi_ops goodix_berlin_acpi;

#define BERLIN_HID       "GDIX9916"
#define BERLIN_MAX_SPEED 15000000U

/* One exclusive SPI connection for a polling client. GPIO ownership and power
 * sequencing stay with the platform during the handoff. */
static void berlin_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	const void*fdt=context->fdt;
	int bus=acpi_dt_parent(fdt,node);
	const char*path=bus<0?NULL:acpi_namespace_lookup(&context->namespace,bus);
	uint64_t select,speed;
	aml_bytes device,resources;
	char name[5];
	if(!path||acpi_dt_get_integer(fdt,node,"reg",&select)||select>UINT16_MAX||
		acpi_dt_get_integer(fdt,node,"spi-max-frequency",&speed)||!speed||
		!dsdt_device_name(name,"GTP","GT",index)){
		acpi_dt_warn("%s has no published SPI bus or speed",fdt_get_name(fdt,node,NULL));
		return;
	}
	if(speed>BERLIN_MAX_SPEED)speed=BERLIN_MAX_SPEED;
	aml_bytes_init(&device);
	aml_bytes_init(&resources);
	aml_gen_rd_spi(&resources,(uint16_t)select,(uint32_t)speed,8,0,0,path);
	aml_gen_name_string8(&device,"_HID",BERLIN_HID);
	aml_gen_name_integer(&device,"_UID",index);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dsdt_add_dependencies(&device,&path,1);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	acpi_dt_info("%s is %s on %s chip select %u at %u Hz",name,BERLIN_HID,path,(unsigned)select,(unsigned)speed);
	aml_bytes_free(&resources);
	aml_bytes_free(&device);
}

const driver_acpi_ops goodix_berlin_acpi={
	.dt_order=ACPI_DT_GOODIX_BERLIN,
	.dt_describe=berlin_add,
};

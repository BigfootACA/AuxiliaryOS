/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* GENI I2C controllers (I2Cn). */

#include"../acpi-dt.h"

static size_t i2c_published;

static const dsdt_serial_bus_part i2c_parts[]={
	{"8996","QCOM240E",NULL},
	{"8150","QCOM0511",NULL},
	{"8250","QCOM2511",NULL},
	{"8350","QCOM1A10",NULL},
	{"8750","QCOMF104","QCOMFFEA"},
};

static void i2c_begin(aml_bytes*scope,acpi_dt_context*context){
	i2c_published=0;
}

/*
 * The _UID ranks the controller by address among the enabled ones, so it
 * does not hang on the order a tree happens to list them in.
 */
static size_t i2c_rank(const void*fdt,int node){
	uint64_t base,other;
	size_t rank=0;
	if(acpi_dt_get_reg(fdt,node,0,&base,NULL))return SIZE_MAX;
	for(int peer=fdt_next_node(fdt,-1,NULL);peer>=0;peer=fdt_next_node(fdt,peer,NULL)){
		if(peer==node||!acpi_dt_is_enabled(fdt,peer)||!acpi_dt_compatible_contains(fdt,peer,"geni-i2c"))continue;
		if(!acpi_dt_get_reg(fdt,peer,0,&other,NULL)&&other<base)rank++;
	}
	return rank;
}

static void i2c_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	size_t uid=i2c_rank(context->fdt,node);
	if(uid==SIZE_MAX)uid=i2c_published;
	if(dsdt_add_serial_bus_controller(scope,context,node,uid,"I2C","IC",i2c_parts,ARRAY_SIZE(i2c_parts)))i2c_published++;
}

static void i2c_end(aml_bytes*scope,acpi_dt_context*context,size_t count){
	dsdt_report_serial_bus("I2C",count,i2c_published);
}

static const char*const i2c_compatible[]={"geni-i2c",NULL};

const acpi_dt_driver acpi_dt_driver_i2c={
	.name="I2C",
	.compatible=i2c_compatible,
	.begin=i2c_begin,
	.add=i2c_add,
	.end=i2c_end,
};

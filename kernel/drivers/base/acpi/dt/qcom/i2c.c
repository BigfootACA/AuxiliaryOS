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

static void i2c_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(dsdt_add_serial_bus_controller(scope,context,node,i2c_published,"I2C","IC",i2c_parts,ARRAY_SIZE(i2c_parts)))i2c_published++;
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

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* GENI SPI controllers (SPIn). */

#include"../acpi-dt.h"

#define SPI_SE_PER_QUP 8

static size_t spi_published;

static const dsdt_serial_bus_part spi_parts[]={
	{"8996","QCOM240C",NULL},
	{"8150","QCOM050F",NULL},
	{"8250","QCOM250F",NULL},
	{"8750","QCOMF186",NULL},
};

/* The _UID is the serial engine's position across the QUP blocks. */
static bool spi_engine_index(const void*fdt,int node,size_t*index){
	int length;
	size_t block;
	uint32_t engine;
	const uint32_t*dmas=fdt_getprop(fdt,node,"dmas",&length);
	if(!gpi_dma_engine(fdt,dmas,length,&block,&engine)||engine>=SPI_SE_PER_QUP)return false;
	*index=(block-1)*SPI_SE_PER_QUP+engine+1;
	return true;
}

static void spi_begin(aml_bytes*scope,acpi_dt_context*context){
	spi_published=0;
}

static void spi_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	size_t uid=spi_published;
	if(acpi_dt_is_compatible(context->fdt,fdt_path_offset(context->fdt,"/"),"qcom,sm8750")&&!spi_engine_index(context->fdt,node,&uid)){
		acpi_dt_warn("%s has no GPI engine; not published",fdt_get_name(context->fdt,node,NULL));
		return;
	}
	if(dsdt_add_serial_bus_controller(scope,context,node,uid,"SPI","SP",spi_parts,ARRAY_SIZE(spi_parts)))spi_published++;
}

static void spi_end(aml_bytes*scope,acpi_dt_context*context,size_t count){
	dsdt_report_serial_bus("SPI",count,spi_published);
}

static const char*const spi_compatible[]={"geni-spi",NULL};

const acpi_dt_driver acpi_dt_driver_spi={
	.name="SPI",
	.compatible=spi_compatible,
	.begin=spi_begin,
	.add=spi_add,
	.end=spi_end,
};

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
	uint64_t cells;
	size_t block;
	const uint32_t*dmas=fdt_getprop(fdt,node,"dmas",&length);
	if(!dmas||length<(int)(4*sizeof(uint32_t)))return false;
	int provider=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(dmas[0]));
	if(provider<0||acpi_dt_get_integer(fdt,provider,"#dma-cells",&cells)||cells!=3)return false;
	if(!gpi_block_number(fdt,provider,&block)||!block)return false;
	uint32_t engine=fdt32_to_cpu(dmas[2]);
	if(engine>=SPI_SE_PER_QUP)return false;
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

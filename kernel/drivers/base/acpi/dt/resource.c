/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-dt.h"

#define DSDT_MAX_WINDOWS 8
#define DSDT_MAX_INTERRUPTS 16

int dsdt_add_registers(aml_bytes*resources,const void*fdt,int node){
	size_t index;
	for(index=0;index<DSDT_MAX_WINDOWS;index++){
		uint64_t base,size;
		if(acpi_dt_get_reg(fdt,node,index,&base,&size))break;
		if(base+size>UINT32_MAX||!size){
			acpi_dt_error(
				"%s window %zu is 0x%llx+0x%llx, which no 32-bit descriptor covers",
				fdt_get_name(fdt,node,NULL),index,(unsigned long long)base,(unsigned long long)size
			);
			return ENOTSUP;
		}
		aml_gen_rd_memory32_fixed(resources,true,(uint32_t)base,(uint32_t)size);
	}
	return index?0:ENOENT;
}

int dsdt_add_register_span(aml_bytes*resources,const void*fdt,int node){
	uint64_t first=UINT64_MAX,last=0;
	size_t index;
	for(index=0;index<DSDT_MAX_WINDOWS;index++){
		uint64_t base,size;
		if(acpi_dt_get_reg(fdt,node,index,&base,&size))break;
		if(!size)continue;
		if(base<first)first=base;
		if(base+size>last)last=base+size;
	}
	if(!index)return ENOENT;
	if(last>UINT32_MAX||last<=first){
		acpi_dt_error(
			"%s spans 0x%llx..0x%llx, which no 32-bit descriptor covers",
			fdt_get_name(fdt,node,NULL),(unsigned long long)first,(unsigned long long)last
		);
		return ENOTSUP;
	}
	aml_gen_rd_memory32_fixed(resources,true,(uint32_t)first,(uint32_t)(last-first));
	return 0;
}

int dsdt_add_interrupts(aml_bytes*resources,const void*fdt,int node){
	uint32_t gsis[DSDT_MAX_INTERRUPTS];
	size_t count;
	for(count=0;count<DSDT_MAX_INTERRUPTS;count++)if(acpi_dt_get_interrupt(fdt,node,count,gsis+count,NULL))break;
	if(!count)return ENOENT;
	aml_gen_rd_interrupt(resources,AML_RD_INT_CONSUMER,gsis,count);
	return 0;
}

int dsdt_add_dt_resources(aml_bytes*resources,const void*fdt,int node){
	int error=dsdt_add_registers(resources,fdt,node);
	if(error)return error;
	dsdt_add_interrupts(resources,fdt,node);
	return 0;
}

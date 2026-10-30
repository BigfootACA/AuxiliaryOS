/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "numa-acpi"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/mm/numa.h>
#include"numa-source-private.h"
#include"../tables/numa-table-private.h"

#define MADT_HEADER_SIZE 44U
#define MADT_GICC 0x0bU
#define MADT_RINTC 24U

static uint32_t get_u32(const void*p){
	uint32_t value;
	memcpy(&value,p,sizeof(value));
	return value;
}

static uint64_t get_u64(const void*p){
	uint64_t value;
	memcpy(&value,p,sizeof(value));
	return value;
}

struct madt_ids{
	numa_acpi_cpu_id_t*ids;
	size_t count;
};

static int add_madt_id(struct madt_ids*ids,uint32_t uid,uint64_t firmware_id){
	numa_acpi_cpu_id_t*next=realloc(ids->ids,(ids->count+1U)*sizeof(*next));
	if(!next)return ENOMEM;
	ids->ids=next;
	ids->ids[ids->count++]=(numa_acpi_cpu_id_t){
		.uid=uid,.firmware_id=firmware_id,
	};
	return 0;
}

static int madt_cpu_id(uint8_t type,const void*data,size_t length,void*context){
	const uint8_t*entry=data;
	struct madt_ids*ids=context;
	if(type==MADT_GICC&&length>=76&&(get_u32(entry+12)&1U))
		return add_madt_id(ids,get_u32(entry+8),get_u64(entry+68));
	if(type==MADT_RINTC&&length>=36&&(get_u32(entry+4)&1U))
		return add_madt_id(ids,get_u32(entry+16),get_u64(entry+8));
	return 0;
}

static int madt_cpu_ids(acpi_table*table,struct madt_ids*ids){
	const acpi_header*header=acpi_table_header(table);
	if(!header||header->length<MADT_HEADER_SIZE)return EINVAL;
	return acpi_subtable_walk(table,MADT_HEADER_SIZE,2,madt_cpu_id,ids);
}

static int numa_acpi_discover(numa_builder_t**out){
	acpi_table*srat=NULL,*madt=NULL,*slit=NULL;
	struct madt_ids ids={0};
	numa_builder_t*builder=NULL;
	const acpi_header*header;
	int error;
	if(!out)return EINVAL;
	*out=NULL;
	error=acpi_table_get("SRAT",1,&srat);
	if(error)return error==ENOENT?ENODEV:error;
	error=acpi_table_get("APIC",1,&madt);
	if(!error)error=madt_cpu_ids(madt,&ids);
	else if(error==ENOENT)error=0;
	if(error)goto done;
	builder=numa_builder_begin(NUMA_SOURCE_ACPI,true);
	if(!builder){error=ENOMEM;goto done;}
	header=acpi_table_header(srat);
	if(!header){error=EINVAL;goto done;}
	error=numa_srat_parse(header,header->length,ids.ids,ids.count,builder);
	if(!error){
		error=acpi_table_get("SLIT",1,&slit);
		if(!error){
			header=acpi_table_header(slit);
			if(!header)error=EINVAL;
			else error=numa_slit_parse(header,header->length,builder);
		}else if(error==ENOENT)error=0;
	}
	if(error){
		numa_builder_abort(builder);
		builder=NULL;
	}
	*out=builder;
done:
	free(ids.ids);
	acpi_table_put(slit);
	acpi_table_put(madt);
	acpi_table_put(srat);
	return error;
}

REGISTER_NUMA_SOURCE(acpi){
	.name="acpi",
	.source=NUMA_SOURCE_ACPI,
	.priority=20,
	.discover=numa_acpi_discover,
};

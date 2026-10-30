/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "numa-srat"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi.h>
#include"numa-table-private.h"

#define SRAT_HEADER_SIZE 48U

enum srat_type{
	SRAT_LAPIC=0,
	SRAT_MEMORY=1,
	SRAT_X2APIC=2,
	SRAT_GICC=3,
	SRAT_GIC_ITS=4,
	SRAT_GENERIC=5,
	SRAT_GENERIC_PORT=6,
	SRAT_RINTC=7,
};

static uint16_t get_u16(const void*p){
	uint16_t value;
	memcpy(&value,p,sizeof(value));
	return value;
}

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

static bool mapped_uid(
	const numa_acpi_cpu_id_t*ids,size_t nr_ids,uint32_t uid,
	uint64_t*firmware_id
){
	*firmware_id=0;
	for(size_t i=0;i<nr_ids;i++)if(ids[i].uid==uid){
		*firmware_id=ids[i].firmware_id;
		return true;
	}
	return false;
}

static int parse_memory(const uint8_t*entry,unsigned length,numa_builder_t*builder){
	if(length<40)return EINVAL;
	uint32_t pxm=get_u32(entry+2),flags=get_u32(entry+28);
	uint64_t base=get_u64(entry+8),size=get_u64(entry+16);
	if(!(flags&1U))return 0;
	if(base>UINT64_MAX-size)return EOVERFLOW;
	if(!size)return 0;
	numa_range_kind_t kind=flags&4U?NUMA_RANGE_NONVOLATILE:
		flags&2U?NUMA_RANGE_HOTPLUG:NUMA_RANGE_AFFINITY;
	return numa_builder_memory(builder,pxm,base,base+size,kind);
}

static int parse_generic(
	const uint8_t*entry,unsigned length,numa_builder_t*builder
){
	if(length<32)return EINVAL;
	uint32_t flags=get_u32(entry+24);
	if(!(flags&1U))return 0;
	if(entry[3]!=1U)return 0;
	return numa_builder_generic(
		builder,get_u16(entry+8),get_u16(entry+10),get_u32(entry+4)
	);
}

static int parse_cpu(
	const uint8_t*entry,unsigned length,const numa_acpi_cpu_id_t*ids,
	size_t nr_ids,numa_builder_t*builder
){
	uint32_t pxm=get_u32(entry+2),identity;
	uint64_t firmware_id;
	uint32_t flags;
	switch(entry[0]){
		case SRAT_LAPIC:
			if(length<16)return EINVAL;
			identity=entry[3];
			flags=get_u32(entry+4);
			if(flags&&!(flags&1U))return 0;
			firmware_id=identity;
			break;
		case SRAT_X2APIC:
			if(length<24)return EINVAL;
			identity=get_u32(entry+8);
			if(!(get_u32(entry+12)&1U))return 0;
			firmware_id=identity;
			break;
		case SRAT_GICC:
			if(length<18)return EINVAL;
			identity=get_u32(entry+6);
			if(!(get_u32(entry+10)&1U))return 0;
			if(!mapped_uid(ids,nr_ids,identity,&firmware_id))return ENOENT;
			break;
		case SRAT_RINTC:
			if(length<20)return EINVAL;
			identity=get_u32(entry+8);
			if(!(get_u32(entry+12)&1U))return 0;
			if(!mapped_uid(ids,nr_ids,identity,&firmware_id))return ENOENT;
			break;
		default:
			return 0;
	}
	return numa_builder_cpu(
		builder,firmware_id,pxm,true
	);
}

int numa_srat_parse(
	const void*table,size_t size,const numa_acpi_cpu_id_t*ids,size_t nr_ids,
	numa_builder_t*builder
){
	const uint8_t*bytes=table;
	if(!table||!builder||size<SRAT_HEADER_SIZE||
		memcmp(bytes,"SRAT",4)||get_u32(bytes+4)<SRAT_HEADER_SIZE||
		get_u32(bytes+4)>size)return EINVAL;
	size_t length=get_u32(bytes+4),offset=SRAT_HEADER_SIZE;
	while(offset<length){
		if(length-offset<2)return EINVAL;
		const uint8_t*entry=bytes+offset;
		unsigned entry_length=entry[1];
		if(entry_length<2||entry_length>length-offset)return EINVAL;
		int error=0;
		if(entry[0]==SRAT_MEMORY)
			error=parse_memory(entry,entry_length,builder);
		else if(entry[0]==SRAT_GIC_ITS)
			error=entry_length<12?EINVAL:0;
		else if(entry[0]==SRAT_GENERIC||entry[0]==SRAT_GENERIC_PORT)
			error=parse_generic(entry,entry_length,builder);
		else error=parse_cpu(entry,entry_length,ids,nr_ids,builder);
		if(error)return error;
		offset+=entry_length;
	}
	return 0;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "numa-slit"
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi.h>
#include"numa-table-private.h"

#define SLIT_HEADER_SIZE 44U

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

static bool nid_known(numa_builder_t*builder,uint32_t nid){
	for(size_t i=0;i<builder->nr_memory;i++)
		if(builder->memory[i].fw_nid==nid)return true;
	for(size_t i=0;i<builder->nr_cpu;i++)
		if(builder->cpu[i].fw_nid==nid)return true;
	return false;
}

int numa_slit_parse(const void*table,size_t size,numa_builder_t*builder){
	const uint8_t*bytes=table;
	if(!table||!builder||size<SLIT_HEADER_SIZE||memcmp(bytes,"SLIT",4)||
		get_u32(bytes+4)<SLIT_HEADER_SIZE||get_u32(bytes+4)>size)return EINVAL;
	uint64_t count=get_u64(bytes+36);
	if(!count||count>NUMA_MAX_NODES||
		count>(get_u32(bytes+4)-SLIT_HEADER_SIZE)/count)goto invalid;
	const uint8_t*distance=bytes+SLIT_HEADER_SIZE;
	for(uint64_t from=0;from<count;from++)for(uint64_t to=0;to<count;to++){
		uint8_t value=distance[from*count+to];
		if((from==to&&value!=NUMA_DIST_LOCAL)||
			(from!=to&&value<=NUMA_DIST_LOCAL))goto invalid;
	}
	for(uint32_t from=0;from<count;from++)for(uint32_t to=0;to<count;to++){
		if(from==to||!nid_known(builder,from)||!nid_known(builder,to))continue;
		int error=numa_builder_distance(
			builder,from,to,distance[(size_t)from*count+to]
		);
		if(error)goto invalid;
	}
	return 0;
invalid:
	log_warn("invalid ACPI SLIT, using local/remote defaults");
	return 0;
}

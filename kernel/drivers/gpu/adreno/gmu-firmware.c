/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdint.h>
#include<string.h>
#include"adreno.h"

static uint32_t adreno_fw_word(const uint8_t*data){
	return (uint32_t)data[0]|((uint32_t)data[1]<<8)|
		((uint32_t)data[2]<<16)|((uint32_t)data[3]<<24);
}
int adreno_gmu_fw_load_legacy(const void*image,size_t size,adreno_gmu_fw_write_fn write,void*context){
	if(!image||!write||!size)return EINVAL;
	if(size>32768U||(size&3U))return EBADMSG;
	return write(context,0U,0U,image,size);
}

static int adreno_fw_block(
	const uint8_t*image,size_t image_size,size_t*cursor,
	const adreno_gmu_fw_region*regions,unsigned region_count,
	unsigned*region,size_t*offset,size_t*block_size
){
	uint32_t address,size;
	uint64_t end;
	if(*cursor>image_size||image_size-*cursor<ADRENO_GMU_FW_HEADER_BYTES)return EBADMSG;
	address=adreno_fw_word(image+*cursor);
	size=adreno_fw_word(image+*cursor+4U);
	if((size&&((address&3U)||(size&3U)))||size>image_size-*cursor-ADRENO_GMU_FW_HEADER_BYTES)return EBADMSG;
	end=(uint64_t)address+size;
	if(end>UINT32_MAX+UINT64_C(1))return EOVERFLOW;
	*region=region_count;
	for(unsigned index=0;index<region_count;index++){
		uint64_t region_end=(uint64_t)regions[index].address+regions[index].size;
		if((uint64_t)address>=regions[index].address&&end<=region_end){
			*region=index;
			*offset=(size_t)(address-regions[index].address);
			break;
		}
	}
	if(*region==region_count&&size)return ENXIO;
	*block_size=size;
	*cursor+=ADRENO_GMU_FW_HEADER_BYTES+size;
	return 0;
}

int adreno_gmu_fw_load(
	const void*source,size_t image_size,const adreno_gmu_fw_region*regions,
	unsigned region_count,adreno_gmu_fw_write_fn write,void*context
){
	const uint8_t*image=source;
	size_t cursor=0;
	unsigned region;
	size_t offset,size;
	int error;
	if(!image||!image_size||!regions||!region_count||!write)return EINVAL;
	for(unsigned index=0;index<region_count;index++)
		if(!regions[index].size||regions[index].size>UINT32_MAX+UINT64_C(1)-regions[index].address)return EINVAL;
	while(cursor<image_size){
		if((error=adreno_fw_block(image,image_size,&cursor,regions,region_count,&region,&offset,&size))!=0)return error;
	}
	cursor=0;
	while(cursor<image_size){
		if((error=adreno_fw_block(image,image_size,&cursor,regions,region_count,&region,&offset,&size))!=0)return error;
		if(size&&(error=write(context,region,offset,image+cursor-size,size))!=0)return error;
	}
	return 0;
}

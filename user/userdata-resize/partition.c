/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <crc.h>
#include <errno.h>
#include <gpt.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "manager.h"
#include "partition.h"

#define GPT_HEADER_BYTES 92U
#define GPT_MAX_SECTOR_BYTES 4096U
#define GPT_ENTRY_BYTES 128U
#define GPT_LIMIT_BYTES (16U*1024*1024)

static uint64_t get_le(const uint8_t *bytes,size_t size){
	uint64_t value=0;
	for(size_t i=0;i<size;i++)value|=(uint64_t)bytes[i]<<(8*i);
	return value;
}

static void put_le(uint8_t *bytes,uint64_t value,size_t size){
	for(size_t i=0;i<size;i++)bytes[i]=(uint8_t)(value>>(8*i));
}

static int read_range(int fd,void *data,size_t len,uint64_t offset){
	if(offset>INT64_MAX||len>(uint64_t)INT64_MAX-offset)return EOVERFLOW;
	uint8_t *bytes=data;
	while(len){
		ssize_t got=pread(fd,bytes,len,(off_t)offset);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)return got<0?errno:EIO;
		bytes+=got;
		offset+=got;
		len-=got;
	}
	return 0;
}

static bool canonical_name(const uint8_t *entry){
	bool ended=false;
	for(unsigned off=56;off<GPT_ENTRY_BYTES;off+=2){
		uint16_t unit=(uint16_t)get_le(entry+off,2);
		if(!unit){ended=true;continue;}
		if(ended||(unit>=0xdc00U&&unit<=0xdfffU))return false;
		if(unit>=0xd800U&&unit<=0xdbffU){
			if(off+2>=GPT_ENTRY_BYTES)return false;
			off+=2;
			unit=(uint16_t)get_le(entry+off,2);
			if(unit<0xdc00U||unit>0xdfffU)return false;
		}
	}
	return true;
}

static int read_copy(int fd,gpt *table,unsigned copy,size_t index,
	const gpt_entry *entry,uint64_t target_sectors,struct resize_partition *result,
	uint8_t *raw){
	gpt_region header,entries;
	if(gpt_regions(table,copy,&header,&entries)<0)return errno;
	if(header.size<512||header.size>GPT_MAX_SECTOR_BYTES||header.size%512)return EUCLEAN;
	int error=read_range(fd,raw,header.size,header.offset);
	if(error)return error;
	uint32_t header_size=(uint32_t)get_le(raw+12,4);
	uint32_t header_crc=(uint32_t)get_le(raw+16,4);
	uint32_t entry_crc=(uint32_t)get_le(raw+88,4);
	uint64_t stride=get_le(raw+84,4),count=get_le(raw+80,4);
	uint64_t entry_bytes=stride*count;
	if(memcmp(raw,"EFI PART",8)||header_size<GPT_HEADER_BYTES||header_size>header.size||
		stride<GPT_ENTRY_BYTES||index>=count||entry_bytes>entries.size||
		entry_bytes>GPT_LIMIT_BYTES)return EUCLEAN;
	memset(raw+16,0,4);
	if(crc32(raw,header_size)!=header_crc)return EUCLEAN;
	if(!copy){
		memcpy(result->disk_guid,raw+56,16);
		result->sector_size=(uint32_t)header.size;
		result->crc[2]=entry_crc;
	}else if(memcmp(result->disk_guid,raw+56,16)||result->sector_size!=header.size||
		result->crc[2]!=entry_crc)return EUCLEAN;
	result->crc[copy]=header_crc;
	if(!target_sectors)return 0;
	uint64_t ratio=header.size/512U;
	if(target_sectors%ratio||target_sectors/ratio-1>UINT64_MAX-entry->first_lba)
		return ERANGE;
	uint8_t *array=malloc((size_t)entry_bytes);
	if(!array)return ENOMEM;
	if((error=read_range(fd,array,(size_t)entry_bytes,entries.offset)))goto out;
	uint8_t *selected=array+index*stride;
	if(crc32(array,(size_t)entry_bytes)!=entry_crc||memcmp(selected+16,entry->guid,16)||
		get_le(selected+32,8)!=entry->first_lba||get_le(selected+40,8)!=entry->last_lba){
		error=EUCLEAN;
		goto out;
	}
	if(!canonical_name(selected)){
		error=ENOTSUP;
		goto out;
	}
	put_le(selected+40,entry->first_lba+target_sectors/ratio-1,8);
	uint32_t next_crc=crc32(array,(size_t)entry_bytes);
	if(!copy)result->target_crc[2]=next_crc;
	else if(result->target_crc[2]!=next_crc){error=EUCLEAN;goto out;}
	put_le(raw+88,next_crc,4);
	result->target_crc[copy]=crc32(raw,header_size);
out:
	free(array);
	return error;
}

int resize_partition_read(struct partmgr_manager *mgr,int fd,size_t index,
	uint64_t target_sectors,struct resize_partition *partition){
	struct resize_partition result={0};
	gpt_entry entry;
	gpt *table=NULL;
	uint8_t *header=NULL;
	int error=0;
	if(target_sectors){
		error=partmgr_manager_load_gpt(mgr,0,NULL);
		if(!error)table=partmgr_manager_gpt(mgr);
	}else if(gpt_load(fd,0,&table)<0)error=errno;
	if(error)return error==EILSEQ?EUCLEAN:error;
	if(gpt_get(table,index,&entry)<0){error=errno;goto out;}
	header=malloc(GPT_MAX_SECTOR_BYTES);
	if(!header){error=ENOMEM;goto out;}
	for(unsigned copy=0;copy<2;copy++){
		error=read_copy(fd,table,copy,index,&entry,target_sectors,&result,header);
		if(error)goto out;
	}
	uint64_t ratio=result.sector_size/512U;
	if(entry.first_lba>UINT64_MAX/ratio||entry.last_lba<entry.first_lba||
		entry.last_lba-entry.first_lba>=UINT64_MAX/ratio){error=ERANGE;goto out;}
	result.start_sector=entry.first_lba*ratio;
	result.sectors=(entry.last_lba-entry.first_lba+1)*ratio;
	memcpy(result.guid,entry.guid,16);
	if(target_sectors&&target_sectors!=result.sectors){
		entry.last_lba=entry.first_lba+target_sectors/ratio-1;
		/* The existing start may predate the editor's default alignment. */
		if(gpt_set_alignment(table,result.sector_size)<0||
			gpt_set_entry(table,index,&entry)<0||gpt_validate(table)<0){error=errno;goto out;}
	}
	*partition=result;
out:
	free(header);
	if(!target_sectors)gpt_free(table);
	return error;
}

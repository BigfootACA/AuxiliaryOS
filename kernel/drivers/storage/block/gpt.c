/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* GUID partition table parser. */

#include<crc.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/core/initdata.h>
#include"block-partition-private.h"

#define GPT_HEADER_MIN_SIZE 92U
#define GPT_ENTRY_MIN_SIZE 128U
#define GPT_MAX_ENTRY_BYTES (16U*1024U*1024U)

static int parse_gpt(gendisk*d,size_t block,sector_t ratio,uint32_t mbr_disk_signature){
	uint8_t*header=NULL,*entries=NULL;
	uint64_t disk_blocks=d->capacity/ratio;
	uint64_t first_usable,last_usable,entry_lba;
	uint32_t header_size,header_crc,entry_count,entry_size,entries_crc;
	size_t entries_bytes,read_bytes;
	unsigned found=0;
	blk_partition_info disk_info={0};
	int first_error=0;
	int r;
	if(unlikely(d->capacity%ratio||disk_blocks<3U))return EINVAL;
	if(unlikely(!(header=malloc(block))))return ENOMEM;
	if((r=blk_read(d,ratio,header,block))!=0)goto out;
	if(memcmp(header,"EFI PART",8U)){
		r=ENOENT;
		goto out;
	}
	header_size=block_partition_le32(header+12U);
	header_crc=block_partition_le32(header+16U);
	first_usable=block_partition_le64(header+40U);
	last_usable=block_partition_le64(header+48U);
	entry_lba=block_partition_le64(header+72U);
	entry_count=block_partition_le32(header+80U);
	entry_size=block_partition_le32(header+84U);
	entries_crc=block_partition_le32(header+88U);
	if(
		header_size<GPT_HEADER_MIN_SIZE||header_size>block||block_partition_le64(header+24U)!=1U||block_partition_le64(header+32U)>=disk_blocks||
		first_usable>last_usable||last_usable>=disk_blocks||!entry_lba||entry_lba>=disk_blocks||!entry_count||
		entry_size<GPT_ENTRY_MIN_SIZE||(entry_size&7U)
	){
		r=EINVAL;
		goto out;
	}
	block_partition_store_le32(header+16U,0);
	if(crc32(header,header_size)!=header_crc){
		r=EINVAL;
		goto out;
	}
	if(entry_count>SIZE_MAX/entry_size){
		r=EOVERFLOW;
		goto out;
	}
	entries_bytes=(size_t)entry_count*entry_size;
	if(!entries_bytes||entries_bytes>GPT_MAX_ENTRY_BYTES||entries_bytes>SIZE_MAX-(block-1U)){
		r=E2BIG;
		goto out;
	}
	read_bytes=round_up(entries_bytes,block);
	if(entry_lba>disk_blocks||read_bytes/block>disk_blocks-entry_lba){
		r=ERANGE;
		goto out;
	}
	if(unlikely(!(entries=malloc(read_bytes)))){
		r=ENOMEM;
		goto out;
	}
	if((r=blk_read(d,entry_lba*ratio,entries,read_bytes))!=0)goto out;
	if(crc32(entries,entries_bytes)!=entries_crc){
		r=EINVAL;
		goto out;
	}
	disk_info.scheme=BLK_PARTITION_GPT;
	disk_info.size_lba=disk_blocks;
	disk_info.mbr_disk_signature=mbr_disk_signature;
	memcpy(disk_info.disk_guid,header+56U,sizeof(disk_info.disk_guid));
	blk_partition_note(d,&disk_info);
	for(unsigned i=0;i<MIN(entry_count,BLOCK_MAX_PARTITIONS);i++){
		const uint8_t*entry=entries+(size_t)i*entry_size;
		char label[FILE_NAME_MAX];
		uint64_t first,last,blocks;
		sector_t start,count;
		blk_partition_info info=disk_info;
		if(block_partition_bytes_zero(entry,16U))continue;
		first=block_partition_le64(entry+32U),last=block_partition_le64(entry+40U);
		if(first<first_usable||first>last||last>last_usable){
			blk_partition_scan_fail(d,EINVAL);
			continue;
		}
		blocks=last-first+1U;
		if(first>UINT64_MAX/ratio||blocks>UINT64_MAX/ratio){
			if(!first_error)first_error=EOVERFLOW;
			continue;
		}
		start=first*ratio,count=blocks*ratio;
		info.number=i+1U;
		info.start_lba=first;
		info.size_lba=blocks;
		memcpy(info.type_guid,entry,sizeof(info.type_guid));
		memcpy(info.unique_guid,entry+16U,sizeof(info.unique_guid));
		info.gpt_attributes=block_partition_le64(entry+48U);
		memcpy(info.gpt_entry,entry,sizeof(info.gpt_entry));
		block_partition_utf16_name(entry,entry_size,label,sizeof(label));
		if((r=blk_partition_add(d,i,start,count,label,&info))!=0){
			if(!first_error)first_error=r;
			continue;
		}
		found++;
	}
	if(first_error)blk_partition_scan_fail(d,first_error);
	r=found?0:first_error?:ENOENT;
out:
	free(entries);
	free(header);
	return r;
}


static int parse(gendisk*disk,const uint8_t*sector,sector_t ratio){
	if(sector[510]!=0x55U||sector[511]!=0xaaU)return ENOENT;
	for(unsigned i=0;i<4U;i++)if(sector[446U+i*16U+4U]==0xeeU)
		return parse_gpt(disk,disk->logical_block_size?:BLOCK_SECTOR_SIZE,ratio,
			block_partition_le32(sector+440U));
	return ENOENT;
}

static const blk_partition_parser parser={.parse=parse};
INITDATA(gpt_partition_parser,INITDATA_PARTITION_PARSER,&parser);

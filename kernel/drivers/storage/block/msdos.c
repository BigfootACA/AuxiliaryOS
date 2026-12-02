/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* DOS master boot record and extended partition parser. */

#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/core/initdata.h>
#include"block-partition-private.h"

#define MBR_EXTENDED_LIMIT (BLOCK_MAX_PARTITIONS*2U)

static int blk_parse_extended_mbr(
	gendisk*d,uint64_t extended_start,const uint8_t*sector,sector_t ratio,
	unsigned*found,unsigned*extended,unsigned depth,blk_partition_info disk_info
){
	size_t block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(depth>64U)return ELOOP;
	for(unsigned slot=0;slot<4U;slot++){
		const uint8_t*entry=sector+446U+slot*16U;
		uint64_t relative_start=block_partition_le32(entry+8U),count=block_partition_le32(entry+12U);
		uint64_t start=extended_start+relative_start;
		int r;
		if(!entry[4]||!count||relative_start>UINT64_MAX-extended_start)continue;
		if(entry[4]==0x05U||entry[4]==0x0fU){
			uint8_t*next;
			if(++*extended>MBR_EXTENDED_LIMIT)return ELOOP;
			if(start>UINT64_MAX/ratio||count>UINT64_MAX/ratio)return EOVERFLOW;
			if(start*ratio>d->capacity||count*ratio>d->capacity-start*ratio)return ERANGE;
			if(!(next=malloc(block)))return ENOMEM;
			r=blk_read(d,start*ratio,next,block);
			if(!r)r=blk_parse_extended_mbr(d,start,next,ratio,found,extended,depth+1U,disk_info);
			free(next);
			if(r&&r!=ENOENT)return r;
			continue;
		}
		if(*found>=BLOCK_MAX_PARTITIONS)return ENOSPC;
		if(start>UINT64_MAX/ratio||count>UINT64_MAX/ratio)return EOVERFLOW;
		if(start*ratio>d->capacity||count*ratio>d->capacity-start*ratio)return ERANGE;
		blk_partition_info info=disk_info;
		info.number=*found+1U;
		info.mbr_relative_number=*found+1U;
		info.start_lba=start;
		info.size_lba=count;
		info.mbr_type=entry[4];
		memcpy(info.mbr_entry,entry,sizeof(info.mbr_entry));
		if(blk_partition_add(d,*found,start*ratio,count*ratio,NULL,&info)!=0)
			return EIO;
		(*found)++;
	}
	return 0;
}

static int blk_parse_mbr_table(gendisk*d,const uint8_t*sector,sector_t ratio){
	size_t block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	unsigned found=0,extended=0;
	blk_partition_info disk_info={
		.scheme=BLK_PARTITION_MBR,
		.size_lba=d->capacity/ratio,
		.mbr_disk_signature=block_partition_le32(sector+440U),
	};
	int first_error=0;
	spinlock_lock(&d->lifetime_lock);
	d->partition=disk_info;
	spinlock_unlock(&d->lifetime_lock);
	blk_disk_notify_policy_change(d);
	for(unsigned i=0;i<4U;i++){
		const uint8_t*entry=sector+446U+i*16U;
		uint64_t logical_start=block_partition_le32(entry+8U),logical_count=block_partition_le32(entry+12U);
		sector_t start,count;
		blk_partition_info info=disk_info;
		int r;
		if(!entry[4]||entry[4]==0xeeU||!logical_count)continue;
		if(entry[4]==0x05U||entry[4]==0x0fU){
			uint8_t*next;
			if(logical_start>UINT64_MAX/ratio||logical_count>UINT64_MAX/ratio){
				if(!first_error)first_error=EOVERFLOW;
				continue;
			}
			if(logical_start*ratio>d->capacity||logical_count*ratio>d->capacity-logical_start*ratio){
				if(!first_error)first_error=ERANGE;
				continue;
			}
			if(!(next=malloc(block))) {first_error=ENOMEM;continue;}
			r=blk_read(d,logical_start*ratio,next,block);
			if(!r)r=blk_parse_extended_mbr(d,logical_start,next,ratio,&found,&extended,0U,disk_info);
			free(next);
			if(r&&r!=ENOENT&&!first_error)first_error=r;
			continue;
		}
		if(logical_start>UINT64_MAX/ratio||logical_count>UINT64_MAX/ratio){
			if(!first_error)first_error=EOVERFLOW;
			continue;
		}
		start=logical_start*ratio,count=logical_count*ratio;
		info.number=i+1U;
		info.mbr_relative_number=i+1U;
		info.start_lba=logical_start;
		info.size_lba=logical_count;
		info.mbr_type=entry[4];
		memcpy(info.mbr_entry,entry,sizeof(info.mbr_entry));
		if((r=blk_partition_add(d,i,start,count,NULL,&info))!=0){
			if(!first_error)first_error=r;
			continue;
		}
		found++;
	}
	return found?0:first_error?:ENOENT;
}


static int parse(gendisk*disk,const uint8_t*sector,sector_t ratio){
	if(sector[510]!=0x55U||sector[511]!=0xaaU)return ENOENT;
	for(unsigned i=0;i<4U;i++)if(sector[446U+i*16U+4U]==0xeeU)return ENOENT;
	return blk_parse_mbr_table(disk,sector,ratio);
}

static const blk_partition_parser parser={.parse=parse};
INITDATA(mbr_partition_parser,INITDATA_PARTITION_PARSER,&parser);

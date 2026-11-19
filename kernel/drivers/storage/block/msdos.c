/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* DOS master boot record and extended partition parser. */

#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/core/initdata.h>
#include"block-partition-private.h"

#define MBR_EXTENDED_LIMIT BLOCK_MAX_PARTITIONS

static bool mbr_is_extended(uint8_t type){
	return type==0x05U||type==0x0fU||type==0x85U;
}

static int blk_parse_extended_mbr(
	gendisk*d,uint64_t base,uint64_t length,sector_t ratio,unsigned*found,blk_partition_info disk_info
){
	size_t block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	uint64_t visited[MBR_EXTENDED_LIMIT],current=base,end=base+length;
	unsigned visited_count=0,number=5;
	uint8_t*sector=malloc(block);
	int r=0;
	if(!sector)return ENOMEM;
	for(;;){
		const uint8_t *entry,*link;
		uint64_t relative,count,start;
		for(unsigned i=0;i<visited_count;i++)if(visited[i]==current){r=ELOOP;goto out;}
		if(visited_count==MBR_EXTENDED_LIMIT){r=ELOOP;goto out;}
		visited[visited_count++]=current;
		if((r=blk_read(d,current*ratio,sector,block)))goto out;
		if(sector[510]!=0x55U||sector[511]!=0xaaU){r=EINVAL;goto out;}
		entry=sector+446U,link=entry+16U;
		if(sector[482U]||sector[498U]){r=EINVAL;goto out;}
		if(entry[4]){
			relative=block_partition_le32(entry+8U),count=block_partition_le32(entry+12U);
			if(mbr_is_extended(entry[4])||entry[4]==0xeeU||!relative||!count){r=EINVAL;goto out;}
			if(relative>end-current){r=ERANGE;goto out;}
			start=current+relative;
			if(start>=end||count>end-start){r=ERANGE;goto out;}
			if(number>BLOCK_MAX_PARTITIONS){r=ENOSPC;goto out;}
			blk_partition_info info=disk_info;
			info.number=number,info.mbr_relative_number=number;
			info.start_lba=start,info.size_lba=count,info.mbr_type=entry[4];
			memcpy(info.mbr_entry,entry,sizeof(info.mbr_entry));
			if((r=blk_partition_add(d,number-1U,start*ratio,count*ratio,NULL,&info)))goto out;
			number++,(*found)++;
		}
		if(!link[4])break;
		if(!mbr_is_extended(link[4])){r=EINVAL;goto out;}
		relative=block_partition_le32(link+8U),count=block_partition_le32(link+12U);
		if(relative>=length||!count||count>length-relative){r=ERANGE;goto out;}
		current=base+relative;
	}
out:
	free(sector);
	return r;
}

static int blk_parse_mbr_table(gendisk*d,const uint8_t*sector,sector_t ratio){
	unsigned found=0;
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
		if(mbr_is_extended(entry[4])){
			if(logical_start>UINT64_MAX/ratio||logical_count>UINT64_MAX/ratio){
				if(!first_error)first_error=EOVERFLOW;
				continue;
			}
			if(logical_start*ratio>d->capacity||logical_count*ratio>d->capacity-logical_start*ratio){
				if(!first_error)first_error=ERANGE;
				continue;
			}
			r=blk_parse_extended_mbr(d,logical_start,logical_count,ratio,&found,disk_info);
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
	return first_error?:found?0:ENOENT;
}


static int parse(gendisk*disk,const uint8_t*sector,sector_t ratio){
	if(sector[510]!=0x55U||sector[511]!=0xaaU)return ENOENT;
	for(unsigned i=0;i<4U;i++)if(sector[446U+i*16U+4U]==0xeeU)return ENOENT;
	return blk_parse_mbr_table(disk,sector,ratio);
}

static const blk_partition_parser parser={.parse=parse};
INITDATA(mbr_partition_parser,INITDATA_PARTITION_PARSER,&parser);

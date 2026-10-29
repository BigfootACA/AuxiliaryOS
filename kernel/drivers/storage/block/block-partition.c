/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Partition parser registry and shared helpers
 *
 */

#include<crc.h>
#include<stdio.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/core/initdata.h>
#include"block-partition-private.h"


unsigned block_extended_minor;

uint32_t block_partition_le32(const uint8_t*p){
	return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}

uint64_t block_partition_le64(const uint8_t*p){
	return (uint64_t)block_partition_le32(p)|(uint64_t)block_partition_le32(p+4U)<<32;
}

void block_partition_store_le32(uint8_t*p,uint32_t value){
	p[0]=(uint8_t)value;
	p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16);
	p[3]=(uint8_t)(value>>24);
}

bool block_partition_bytes_zero(const uint8_t*data,size_t length){
	for(size_t i=0;i<length;i++)if(data[i])return false;
	return true;
}

bool block_partition_name_append(char*name,size_t length,size_t*used,uint32_t codepoint){
	unsigned bytes;
	if(codepoint<=0x7fU)bytes=1;
	else if(codepoint<=0x7ffU)bytes=2;
	else if(codepoint<=0xffffU)bytes=3;
	else bytes=4;
	if(*used+bytes>=length)return false;
	if(bytes==1)name[(*used)++]=(char)codepoint;
	else if(bytes==2){
		name[(*used)++]=(char)(0xc0U|(codepoint>>6));
		name[(*used)++]=(char)(0x80U|(codepoint&0x3fU));
	}else if(bytes==3){
		name[(*used)++]=(char)(0xe0U|(codepoint>>12));
		name[(*used)++]=(char)(0x80U|((codepoint>>6)&0x3fU));
		name[(*used)++]=(char)(0x80U|(codepoint&0x3fU));
	}else{
		name[(*used)++]=(char)(0xf0U|(codepoint>>18));
		name[(*used)++]=(char)(0x80U|((codepoint>>12)&0x3fU));
		name[(*used)++]=(char)(0x80U|((codepoint>>6)&0x3fU));
		name[(*used)++]=(char)(0x80U|(codepoint&0x3fU));
	}
	return true;
}

void block_partition_utf16_name(const uint8_t*entry,size_t entry_size,char*name,size_t length){
	size_t units=entry_size>56U?MIN((entry_size-56U)/2U,36U):0,used=0;
	for(size_t index=0;index<units;index++){
		uint32_t codepoint=(uint32_t)entry[56U+index*2U]|(uint32_t)entry[57U+index*2U]<<8;
		if(!codepoint)break;
		if(codepoint>=0xd800U&&codepoint<=0xdbffU&&index+1U<units){
			uint32_t low=(uint32_t)entry[58U+index*2U]|(uint32_t)entry[59U+index*2U]<<8;
			if(low>=0xdc00U&&low<=0xdfffU){
				codepoint=0x10000U+((codepoint-0xd800U)<<10)+(low-0xdc00U);
				index++;
			}else codepoint=0xfffdU;
		}else if(codepoint>=0xdc00U&&codepoint<=0xdfffU)codepoint=0xfffdU;
		if(!block_partition_name_append(name,length,&used,codepoint))break;
	}
	name[used]=0;
}

int blk_partition_add(gendisk*d,unsigned index,sector_t start,sector_t count,const char*label,const blk_partition_info*info){
	gendisk*p;
	unsigned extended_minor;
	int used;
	int r;
	if(unlikely(!d||index>=BLOCK_MAX_PARTITIONS||!count))return EINVAL;
	if(d->partitions[index])return EEXIST;
	if(unlikely(start>d->capacity||count>d->capacity-start||d->start_sector>UINT64_MAX-start))return ERANGE;
	if(unlikely(!(p=zalloc(sizeof(*p)))))return ENOMEM;
	used=snprintf(p->name,sizeof(p->name),"%s%u",d->name,index+1U);
	if(unlikely(used<0||(size_t)used>=sizeof(p->name))){
		free(p);
		return ENAMETOOLONG;
	}
	if(index<BLOCK_LEGACY_PARTITIONS)
		p->dev=makedev(major(d->dev),minor(d->dev)+index+1U);
	else{
		extended_minor=__atomic_fetch_add(&block_extended_minor,1U,__ATOMIC_RELAXED);
		p->dev=makedev(BLOCK_EXTENDED_MAJOR,extended_minor);
	}
	if(label)strlcpy(p->part_label,label,sizeof(p->part_label));
	p->partition.number=index+1U;
	if(info)p->partition=*info;
	else{
		p->partition.start_lba=d->start_sector/BLOCK_SECTOR_SIZE+start/BLOCK_SECTOR_SIZE;
		p->partition.size_lba=count/BLOCK_SECTOR_SIZE;
	}
	p->capacity=count;
	p->start_sector=d->start_sector+start;
	p->logical_block_size=d->logical_block_size;
	p->physical_block_size=d->physical_block_size;
	p->io_align=d->io_align;
	p->minimum_io_size=d->minimum_io_size;
	p->optimal_io_size=d->optimal_io_size;
	if(d->physical_block_size){
		unsigned physical=d->physical_block_size;
		unsigned shift=(unsigned)(start%(physical/BLOCK_SECTOR_SIZE))*BLOCK_SECTOR_SIZE;
		p->alignment_offset=(unsigned)(((uint64_t)d->alignment_offset+physical-shift)%physical);
	}
	p->read_only=d->read_only;
	p->hardware_read_only=d->hardware_read_only;
	p->removable=d->removable;
	p->no_media=d->no_media;
	p->write_caching=d->write_caching;
	p->identity=d->identity;
	p->queue=d->queue,p->ops=d->ops,p->private=d->private,p->parent=d;
	d->partitions[index]=p;
	if((r=add_disk(p))!=0){
		d->partitions[index]=NULL;
		free(p);
		return r;
	}
	/* Android dynamic partitions live inside "super"; map them as dm devices. */
	if(label&&!strcmp(label,"super"))(void)dm_android_super_scan(p);
	return 0;
}

int blk_partition_publish(gendisk*disk,const blk_partition_info*info,const char*label){
	unsigned index=0;
	if(!disk||!info||!info->size_lba||info->start_lba>UINT64_MAX)return EINVAL;
	while(index<BLOCK_MAX_PARTITIONS&&disk->partitions[index])index++;
	if(index==BLOCK_MAX_PARTITIONS)return ENOSPC;
	return blk_partition_add(
		disk,index,(sector_t)(info->start_lba*BLOCK_SECTOR_SIZE),
		(sector_t)(info->size_lba*BLOCK_SECTOR_SIZE),label,info
	);
}

static int partition_parse(gendisk*disk,const uint8_t*sector,sector_t ratio){
	int result=ENOENT;
	FOREACH_INITDATA(INITDATA_PARTITION_PARSER,item){
		const blk_partition_parser*parser=item.data?item.data->value:NULL;
		if(!parser||!parser->parse)continue;
		result=parser->parse(disk,sector,ratio);
		if(result!=ENOENT)return result;
	}
	return result;
}

int blk_parse_partitions(gendisk*disk){
	uint8_t*sector;
	size_t block;
	sector_t ratio;
	int r;
	if(unlikely(!disk||disk->parent))RET(EINVAL);
	block=disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	ratio=block/BLOCK_SECTOR_SIZE;
	if(unlikely(block<BLOCK_SECTOR_SIZE||block%BLOCK_SECTOR_SIZE||!ratio))RET(EINVAL);
	if(unlikely((r=blk_disk_enter_io(disk))))return r;
	if(unlikely(!(sector=malloc(block)))){
		r=ENOMEM;
		goto out;
	}
	r=blk_read(disk,0,sector,block);
	if(!r)r=partition_parse(disk,sector,ratio);
	free(sector);
out:
	blk_disk_exit_io(disk);
	return r;
}

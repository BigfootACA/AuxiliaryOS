/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * MBR primary partition discovery
 *
 */

#include<kernel/block.h>
#include"../storage/block/block-partition-private.h"
#include<stdio.h>

static unsigned block_extended_minor;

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
	if(info)p->partition=*info;
	p->queue=d->queue,p->ops=d->ops,p->private=d->private,p->parent=d;
	d->partitions[index]=p;
	if((r=add_disk(p))!=0){
		d->partitions[index]=NULL;
		free(p);
		return r;
	}
	return 0;
}

static uint32_t le32(const uint8_t*p){
	return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}

int blk_parse_mbr(gendisk*d){
	uint8_t*sector;
	size_t block;
	unsigned i;
	int found=0,r;
	if(unlikely(!d||d->parent))RET(EINVAL);
	block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(unlikely(!(sector=malloc(block))))RET(ENOMEM);
	if(unlikely((r=blk_read(d,0,sector,block))!=0)){
		free(sector);
		return r;
	}
	if(sector[510]!=0x55||sector[511]!=0xaa){
		free(sector);
		return blk_parse_eltorito(d);
	}
	for(i=0;i<BLOCK_MAX_PARTITIONS;i++){
		uint8_t*e=sector+446+i*16;
		uint64_t start=le32(e+8),count=le32(e+12);
		size_t n;
		gendisk*p;
		if(!e[4]||!count)continue;
		if(start>d->capacity||count>d->capacity-start)continue;
		if(unlikely(!(p=zalloc(sizeof(*p)))))continue;
		p->dev=makedev(major(d->dev),minor(d->dev)+i+1);
		p->capacity=count;
		p->start_sector=d->start_sector+start;
		p->logical_block_size=d->logical_block_size;
		p->read_only=d->read_only;
		p->queue=d->queue,p->ops=d->ops,p->private=d->private,p->parent=d;
		strlcpy(p->name,d->name,sizeof(p->name));
		n=strlen(p->name);
		if(n+2>=sizeof(p->name)){
			free(p);
			continue;
		}
		p->name[n]=(char)('1'+i);
		p->name[n+1]=0;
		if((r=add_disk(p))!=0){
			free(p);
			continue;
		}
		d->partitions[i]=p;
		found++;
	}
	free(sector);
	return found?0:ENOENT;
}

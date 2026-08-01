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
		RET(ENOENT);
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

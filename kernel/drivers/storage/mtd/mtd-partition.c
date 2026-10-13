/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/storage/mtd.h>

static int part_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf){
	return mtd_read(mtd->parent,mtd->offset+from,len,retlen,buf);
}

static int part_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf){
	return mtd_write(mtd->parent,mtd->offset+to,len,retlen,buf);
}

static int part_erase(mtd_info*mtd,mtd_erase_info*erase){
	return mtd_erase(mtd->parent,mtd->offset+erase->addr,erase->len);
}

static int part_read_oob(mtd_info*mtd,uint64_t from,uint32_t ooboffs,size_t len,size_t*retlen,void*buf){
	return mtd_read_oob(mtd->parent,mtd->offset+from,ooboffs,len,retlen,buf);
}

static int part_write_oob(mtd_info*mtd,uint64_t to,uint32_t ooboffs,size_t len,size_t*retlen,const void*buf){
	return mtd_write_oob(mtd->parent,mtd->offset+to,ooboffs,len,retlen,buf);
}

static int part_block_isbad(mtd_info*mtd,uint64_t offset){
	return mtd_block_isbad(mtd->parent,mtd->offset+offset);
}

static int part_block_markbad(mtd_info*mtd,uint64_t offset){
	return mtd_block_markbad(mtd->parent,mtd->offset+offset);
}

int mtd_add_partition(
	mtd_info*parent,const char*name,uint64_t offset,uint64_t size,
	bool readonly,mtd_info**out
){
	mtd_info*part;
	char*copy;
	int r;
	if(out)*out=NULL;
	if(unlikely(!parent||!name||!name[0]||offset>=parent->size))RET(EINVAL);
	if(!size)size=parent->size-offset;
	else if(size>parent->size-offset)size=parent->size-offset;
	if(parent->erasesize&&(offset%parent->erasesize||
		(offset+size)%parent->erasesize))readonly=true;
	if(mtd_partition_overlaps(parent,offset,size))RET(EEXIST);
	if(unlikely(!(copy=strdup(name))))RET(ENOMEM);
	if(unlikely(!(part=zalloc(sizeof(*part))))){
		free(copy);
		RET(ENOMEM);
	}
	part->name=copy;
	part->type=parent->type;
	part->flags=readonly?parent->flags&~MTD_WRITEABLE:parent->flags;
	part->size=size;
	part->erasesize=parent->erasesize;
	part->writesize=parent->writesize;
	part->oobsize=parent->oobsize;
	part->oobavail=parent->oobavail;
	part->ecc_strength=parent->ecc_strength;
	part->ecc_step_size=parent->ecc_step_size;
	part->dev=parent->dev;
	part->parent=parent;
	part->offset=offset;
	part->_read=part_read;
	part->_write=part_write;
	part->_erase=part_erase;
	if(parent->_read_oob)part->_read_oob=part_read_oob;
	if(parent->_write_oob)part->_write_oob=part_write_oob;
	if(parent->_block_isbad)part->_block_isbad=part_block_isbad;
	if(parent->_block_markbad)part->_block_markbad=part_block_markbad;
	if(unlikely((r=mtd_register(part))!=0)){
		free(copy);
		free(part);
		return r;
	}
	if(out)*out=part;
	return 0;
}

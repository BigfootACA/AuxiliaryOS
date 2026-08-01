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
#include<kernel/mtd.h>

static int part_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf){
	return mtd_read(mtd->parent,mtd->offset+from,len,retlen,buf);
}

static int part_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf){
	return mtd_write(mtd->parent,mtd->offset+to,len,retlen,buf);
}

static int part_erase(mtd_info*mtd,mtd_erase_info*erase){
	return mtd_erase(mtd->parent,mtd->offset+erase->addr,erase->len);
}

int mtd_add_partition(
	mtd_info*parent,const char*name,uint64_t offset,uint64_t size,
	bool readonly,mtd_info**out
){
	mtd_info*part;
	char*copy;
	int r;
	if(out)*out=NULL;
	if(unlikely(!parent||!name||!name[0]||!size))RET(EINVAL);
	if(unlikely(offset>parent->size||size>parent->size-offset))RET(EINVAL);
	if(unlikely(parent->erasesize&&(offset%parent->erasesize||size%parent->erasesize)))RET(EINVAL);
	if(unlikely(mtd_partition_overlaps(parent,offset,size)))RET(EEXIST);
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
	part->dev=parent->dev;
	part->parent=parent;
	part->offset=offset;
	part->_read=part_read;
	part->_write=part_write;
	part->_erase=part_erase;
	if(unlikely((r=mtd_register(part))!=0)){
		free(copy),free(part);
		return r;
	}
	if(out)*out=part;
	return 0;
}

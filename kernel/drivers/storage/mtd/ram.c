/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/storage/mtd.h>

typedef struct mtd_ram_state{
	uint8_t*memory;
}mtd_ram_state;

static int ram_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf){
	mtd_ram_state*state=mtd->priv;
	if(unlikely(!state||!state->memory))RET(EINVAL);
	memcpy(buf,state->memory+from,len);
	*retlen=len;
	return 0;
}

static int ram_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf){
	mtd_ram_state*state=mtd->priv;
	const uint8_t*src=buf;
	size_t i;
	if(unlikely(!state||!state->memory))RET(EINVAL);
	for(i=0;i<len;i++)if((state->memory[to+i]&src[i])!=src[i])RET(EIO);
	for(i=0;i<len;i++)state->memory[to+i]&=src[i];
	*retlen=len;
	return 0;
}

static int ram_erase(mtd_info*mtd,mtd_erase_info*erase){
	mtd_ram_state*state=mtd->priv;
	if(unlikely(!state||!state->memory||!erase))RET(EINVAL);
	memset(state->memory+erase->addr,0xff,(size_t)erase->len);
	return 0;
}

int mtd_ram_register(
	mtd_info*mtd,const char*name,void*memory,uint64_t size,uint32_t erasesize
){
	mtd_ram_state*state;
	int r;
	if(unlikely(!mtd||!name||!memory||!size||!erasesize||size>SIZE_MAX))RET(EINVAL);
	if(unlikely(!(state=zalloc(sizeof(*state)))))RET(ENOMEM);
	state->memory=memory;
	mtd->name=name;
	mtd->type=MTD_NORFLASH;
	mtd->flags=MTD_WRITEABLE|MTD_BIT_WRITEABLE;
	mtd->size=size;
	mtd->erasesize=erasesize;
	mtd->writesize=1;
	mtd->priv=state;
	mtd->_read=ram_read;
	mtd->_write=ram_write;
	mtd->_erase=ram_erase;
	if(unlikely((r=mtd_register(mtd))!=0)){
		free(state),mtd->priv=NULL;
		return r;
	}
	return 0;
}

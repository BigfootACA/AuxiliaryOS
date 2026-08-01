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
#include<stdio.h>
#include<string.h>
#include<kernel/filesystem.h>
#include<kernel/mtd.h>

int mtd_selftest(void){
	static unsigned id;
	uint8_t*memory;
	uint8_t in[4]={0xf0,0x0f,0xaa,0x55},out[4];
	mtd_info*mtd,*part=NULL;
	file*fo=NULL;
	char*name,*partname,*registered_partname,devpath[32];
	size_t done=0;
	int r;
	if(unlikely(!(memory=malloc(256))||!(mtd=zalloc(sizeof(*mtd)))||
		!(name=malloc(32))||!(partname=malloc(32)))){
		free(memory),free(mtd),free(name),free(partname);
		RET(ENOMEM);
	}
	snprintf(name,32,"ram-nor-test-%u",id);
	snprintf(partname,32,"ram-nor-test-%u-ro",id++);
	memset(memory,0xff,256),memset(out,0,sizeof(out));
	if(unlikely((r=mtd_ram_register(mtd,name,memory,256,64))!=0))return r;
	if(unlikely((r=mtd_write(mtd,0,sizeof(in),&done,in))!=0||done!=sizeof(in)))RET(EIO);
	if(unlikely((r=mtd_read(mtd,0,sizeof(out),&done,out))!=0||done!=sizeof(out)||memcmp(in,out,sizeof(in))))RET(EIO);
	out[0]=0xff;
	if(unlikely(mtd_write(mtd,0,1,&done,out)!=EIO))RET(EIO);
	if(unlikely(mtd_erase(mtd,0,64)!=0||memory[0]!=0xff))RET(EIO);
	if(unlikely(mtd_erase(mtd,1,64)!=EINVAL))RET(EIO);
	if(unlikely(mtd_add_partition(mtd,partname,64,64,true,&part)!=0||!part))RET(EIO);
	if(unlikely(mtd_write(part,0,1,&done,in)!=EROFS))RET(EIO);
	if(unlikely(mtd_add_partition(mtd,"overlap",64,64,false,NULL)!=EEXIST))RET(EIO);
	if(unlikely(mtd_get_by_name(name)!=mtd||mtd_get_by_index(mtd->index)!=mtd))RET(EIO);
	registered_partname=(char*)part->name;
	if(unlikely(mtd_unregister(part)!=0||mtd_get_by_name(partname)))RET(EIO);
	free(registered_partname),free(part),part=NULL;
	if(unlikely(snprintf(devpath,sizeof(devpath),"/dev/mtd%d",mtd->index)<=0||
		file_open(NULL,&fo,devpath,FILE_READ)!=0||!fo))RET(EIO);
	if(unlikely(mtd_unregister(mtd)!=EBUSY))RET(EIO);
	file_unref(fo),fo=NULL;
	if(unlikely(mtd_unregister(mtd)!=0||mtd_get_by_name(name)||
		mtd_read(mtd,0,sizeof(out),&done,out)!=ENODEV||
		file_open(NULL,&fo,devpath,FILE_READ)!=ENOENT))RET(EIO);
	free(mtd->priv),free(memory),free(mtd),free(name),free(partname);
	return 0;
}

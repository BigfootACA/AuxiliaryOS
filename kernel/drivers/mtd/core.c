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
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/spinlock.h>
#include<kernel/filesystem.h>
#include<kernel/devtmpfs.h>
#include<kernel/mtd.h>

#define MTD_CHAR_MAJOR 90

static spinlock mtd_lock=spinlock_initiator;
static mtd_info*mtd_devices;
static int mtd_next_index;

static int mtd_get_live(mtd_info*mtd){
	int r=0;
	spinlock_lock(&mtd_lock);
	if(!mtd->registered||mtd->unregistering)r=ENODEV;
	else mtd->users++;
	spinlock_unlock(&mtd_lock);
	return r;
}

static void mtd_put_live(mtd_info*mtd){
	spinlock_lock(&mtd_lock);
	if(mtd->users)mtd->users--;
	spinlock_unlock(&mtd_lock);
}

static void mtd_unlink_locked(mtd_info*mtd){
	mtd_info**link=&mtd_devices;
	while(*link&&*link!=mtd)link=&(*link)->next;
	if(*link)*link=mtd->next;
	mtd->next=NULL;
}

static bool mtd_range_valid(mtd_info*mtd,uint64_t off,uint64_t len){
	return mtd&&off<=mtd->size&&len<=mtd->size-off;
}

mtd_info*mtd_get_by_index(int index){
	mtd_info*mtd;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd&&mtd->index!=index;mtd=mtd->next);
	spinlock_unlock(&mtd_lock);
	return mtd;
}

mtd_info*mtd_get_by_name(const char*name){
	mtd_info*mtd=NULL;
	if(unlikely(!name))return NULL;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd&&strcmp(mtd->name,name);mtd=mtd->next);
	spinlock_unlock(&mtd_lock);
	return mtd;
}

bool mtd_partition_overlaps(mtd_info*parent,uint64_t offset,uint64_t size){
	mtd_info*mtd;
	bool found=false;
	if(unlikely(!parent||!size||offset>UINT64_MAX-size))return true;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd;mtd=mtd->next){
		if(mtd->parent!=parent)continue;
		if(offset<mtd->offset+mtd->size&&mtd->offset<offset+size){
			found=true;
			break;
		}
	}
	spinlock_unlock(&mtd_lock);
	return found;
}

mtd_info*get_mtd_device(mtd_info*mtd,int index){
	if(mtd)return mtd;
	return mtd_get_by_index(index);
}

mtd_info*get_mtd_device_nm(const char*name){
	return mtd_get_by_name(name);
}

int mtd_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf){
	int r;
	if(retlen)*retlen=0;
	if(unlikely(!mtd||!retlen||(!buf&&len)))RET(EINVAL);
	if(unlikely(!mtd->_read))RET(ENOTSUP);
	if(unlikely(!mtd_range_valid(mtd,from,len)))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_read(mtd,from,len,retlen,buf);
	mtd_put_live(mtd);
	return r;
}

int mtd_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf){
	int r;
	if(retlen)*retlen=0;
	if(unlikely(!mtd||!retlen||(!buf&&len)))RET(EINVAL);
	if(unlikely(!(mtd->flags&MTD_WRITEABLE)))RET(EROFS);
	if(unlikely(!mtd->_write))RET(ENOTSUP);
	if(unlikely(!mtd_range_valid(mtd,to,len)))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_write(mtd,to,len,retlen,buf);
	mtd_put_live(mtd);
	return r;
}

int mtd_erase(mtd_info*mtd,uint64_t addr,uint64_t len){
	mtd_erase_info erase={.addr=addr,.len=len};
	int r;
	if(unlikely(!mtd))RET(EINVAL);
	if(unlikely(!(mtd->flags&MTD_WRITEABLE)))RET(EROFS);
	if(unlikely(!mtd->_erase))RET(ENOTSUP);
	if(unlikely(!mtd_range_valid(mtd,addr,len)))RET(EINVAL);
	if(unlikely(!mtd->erasesize||addr%mtd->erasesize||len%mtd->erasesize))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_erase(mtd,&erase);
	mtd_put_live(mtd);
	return r;
}

static int mtd_fop_open(file*fo,void*data){
	mtd_info*mtd=data;
	if(unlikely(!fo||!mtd))RET(EINVAL);
	if(unlikely(has_bit(fo->flags,FILE_WRITE)&&!(mtd->flags&MTD_WRITEABLE)))RET(EROFS);
	CHKRET(mtd_get_live(mtd));
	fo->private=mtd;
	return 0;
}

static int mtd_fop_close(file*fo){
	mtd_info*mtd;
	if(unlikely(!fo||!(mtd=fo->private)))RET(EINVAL);
	fo->private=NULL;
	mtd_put_live(mtd);
	return 0;
}

static int mtd_fop_read(file*fo,void*buf,size_t len,size_t*done){
	mtd_info*mtd;
	size_t count;
	int r;
	if(unlikely(!fo||!(mtd=fo->private)||!done||fo->pos<0))RET(EINVAL);
	*done=0;
	if((uint64_t)fo->pos>=mtd->size)return 0;
	count=MIN(len,(size_t)(mtd->size-(uint64_t)fo->pos));
	r=mtd_read(mtd,(uint64_t)fo->pos,count,done,buf);
	if(*done>count)*done=count;
	fo->pos+=(off_t)*done;
	return r;
}

static int mtd_fop_write(file*fo,const void*buf,size_t len,size_t*done){
	mtd_info*mtd;
	size_t count;
	int r;
	if(unlikely(!fo||!(mtd=fo->private)||!done||fo->pos<0))RET(EINVAL);
	*done=0;
	if((uint64_t)fo->pos>=mtd->size)return len?ENOSPC:0;
	count=MIN(len,(size_t)(mtd->size-(uint64_t)fo->pos));
	r=mtd_write(mtd,(uint64_t)fo->pos,count,done,buf);
	if(*done>count)*done=count;
	fo->pos+=(off_t)*done;
	return r;
}

static int mtd_fop_get_size(file*fo,size_t*size){
	mtd_info*mtd;
	if(unlikely(!fo||!(mtd=fo->private)||!size))RET(EINVAL);
	if(unlikely(mtd->size>SIZE_MAX))RET(EOVERFLOW);
	*size=(size_t)mtd->size;
	return 0;
}

static const file_operations mtd_fops={
	.open=mtd_fop_open,
	.close=mtd_fop_close,
	.read=mtd_fop_read,
	.write=mtd_fop_write,
	.get_size=mtd_fop_get_size,
};

int mtd_register(mtd_info*mtd){
	char devname[32];
	mtd_info*cur;
	int index,r;
	mode_t mode;
	if(unlikely(!mtd||!mtd->name||!mtd->name[0]||mtd->size==0))RET(EINVAL);
	if(unlikely(strlen(mtd->name)>=FILE_NAME_MAX))RET(ENAMETOOLONG);
	if(unlikely(!mtd->_read||!mtd->writesize))RET(EINVAL);
	if(unlikely((mtd->flags&MTD_WRITEABLE)&&(!mtd->_write||!mtd->_erase)))RET(EINVAL);
	if(unlikely(mtd->erasesize&&mtd->size%mtd->erasesize))RET(EINVAL);
	spinlock_lock(&mtd_lock);
	for(cur=mtd_devices;cur;cur=cur->next)if(!strcmp(cur->name,mtd->name))break;
	if(cur||mtd->registered||mtd->unregistering||mtd->users){
		spinlock_unlock(&mtd_lock);
		RET(cur?EEXIST:EBUSY);
	}
	index=mtd_next_index++;
	mtd->index=index;
	mtd->next=mtd_devices;
	mtd_devices=mtd;
	mtd->registered=true;
	spinlock_unlock(&mtd_lock);
	if(snprintf(devname,sizeof(devname),"mtd%d",index)<=0)RET(EINVAL);
	mode=S_IRUSR|S_IRGRP|S_IROTH;
	if(mtd->flags&MTD_WRITEABLE)mode|=S_IWUSR|S_IWGRP;
	if(unlikely((r=devfs_register(devname,FILE_CHAR,makedev(MTD_CHAR_MAJOR,index*2),mode,&mtd_fops,mtd))!=0)){
		spinlock_lock(&mtd_lock);
		mtd_unlink_locked(mtd);
		mtd->next=NULL,mtd->registered=false;
		spinlock_unlock(&mtd_lock);
		return r;
	}
	return 0;
}

int mtd_unregister(mtd_info*mtd){
	mtd_info*cur;
	char devname[32];
	int r;
	if(unlikely(!mtd))RET(EINVAL);
	spinlock_lock(&mtd_lock);
	if(!mtd->registered||mtd->unregistering)r=ENODEV;
	else if(mtd->users)r=EBUSY;
	else{
		r=0;
		for(cur=mtd_devices;cur;cur=cur->next)
			if(cur->parent==mtd){r=EBUSY;break;}
		if(!r)mtd->unregistering=true;
	}
	spinlock_unlock(&mtd_lock);
	if(unlikely(r))return r;
	if(snprintf(devname,sizeof(devname),"mtd%d",mtd->index)<=0)r=EINVAL;
	else r=devfs_unregister(devname,FILE_CHAR,
		makedev(MTD_CHAR_MAJOR,mtd->index*2));
	if(unlikely(r)){
		spinlock_lock(&mtd_lock);
		mtd->unregistering=false;
		spinlock_unlock(&mtd_lock);
		return r;
	}
	spinlock_lock(&mtd_lock);
	mtd_unlink_locked(mtd);
	mtd->next=NULL,mtd->registered=false,mtd->unregistering=false;
	spinlock_unlock(&mtd_lock);
	return 0;
}

int mtd_del_partitions(mtd_info*parent){
	mtd_info*part;
	int r;
	if(unlikely(!parent))RET(EINVAL);
	for(;;){
		spinlock_lock(&mtd_lock);
		for(part=mtd_devices;part&&part->parent!=parent;part=part->next);
		spinlock_unlock(&mtd_lock);
		if(!part)return 0;
		if(unlikely((r=mtd_unregister(part))!=0))return r;
		free((char*)part->name);
		free(part);
	}
}

int add_mtd_device(mtd_info*mtd){
	return mtd_register(mtd);
}

/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Special-device registry and devtmpfs mount
 *
 */

#define TAG "devtmpfs"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/filesystem.h>
#include<kernel/devtmpfs.h>

typedef struct devfs_entry{
	char name[FILE_NAME_MAX];
	file_type type;
	dev_t rdev;
	mode_t mode;
	const file_operations*ops;
	void*data;
}devfs_entry;

static list_ext*devices=NULL;
static spinlock devices_lock=spinlock_initiator;
static file*dev_root=NULL;

static devfs_entry*lookup_rdev_locked(file_type type,dev_t rdev){
	list_ext*l;
	if((l=list_first_ext(devices)))do{
		LIST_DATA_DECLARE(e,l,devfs_entry*);
		if(e&&e->type==type&&e->rdev==rdev)return e;
	}while((l=list_next_ext(l)));
	return NULL;
}

static devfs_entry*lookup_name_locked(const char*name){
	list_ext*l;
	if((l=list_first_ext(devices)))do{
		LIST_DATA_DECLARE(e,l,devfs_entry*);
		if(e&&strcmp(e->name,name)==0)return e;
	}while((l=list_next_ext(l)));
	return NULL;
}

static int populate_one(devfs_entry*e){
	int r;
	if(unlikely(!e||!dev_root))RET(EINVAL);
	r=file_mknod(dev_root,NULL,e->name,e->type,e->mode,e->rdev);
	return r==EEXIST?0:r;
}

int devfs_register(
	const char*name,file_type type,dev_t rdev,mode_t mode,
	const file_operations*ops,void*data
){
	int r=0;
	devfs_entry*e;
	if(unlikely(!name||!name[0]||strlen(name)>=FILE_NAME_MAX))RET(EINVAL);
	if(unlikely(strchr(name,'/')||!ops))RET(EINVAL);
	if(unlikely(type!=FILE_CHAR&&type!=FILE_BLOCK))RET(EINVAL);
	if(unlikely(!(e=zalloc(sizeof(devfs_entry)))))RET(ENOMEM);
	strlcpy(e->name,name,sizeof(e->name));
	e->type=type,e->rdev=rdev,e->mode=mode,e->ops=ops,e->data=data;
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name))r=EEXIST;
	else if(list_obj_add_new(&devices,e)!=0)r=errno?:ENOMEM;
	spinlock_unlock(&devices_lock);
	if(unlikely(r!=0)){
		free(e);
		RET(r);
	}
	if(dev_root&&unlikely((r=populate_one(e))!=0)){
		log_warn("create /dev/%s failed: %s",name,strerror(r));
		spinlock_lock(&devices_lock);
		list_obj_del_data(&devices,e,NULL);
		spinlock_unlock(&devices_lock);
		free(e);
		RET(r);
	}
	return 0;
}

int devfs_unregister(const char*name,file_type type,dev_t rdev){
	devfs_entry*e;
	file*node=NULL;
	int r;
	if(unlikely(!name||!name[0]||strlen(name)>=FILE_NAME_MAX))RET(EINVAL);
	spinlock_lock(&devices_lock);
	e=lookup_name_locked(name);
	if(!e||e->type!=type||e->rdev!=rdev){
		spinlock_unlock(&devices_lock);
		RET(ENODEV);
	}
	spinlock_unlock(&devices_lock);
	if(dev_root){
		r=file_lookup(dev_root,&node,name,FILE_READ);
		if(r!=ENOENT&&unlikely(r!=0))return r;
		if(node){
			r=file_remove(node);
			file_unref(node);
			if(unlikely(r!=0))return r;
		}
	}
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name)!=e){
		spinlock_unlock(&devices_lock);
		RET(ENODEV);
	}
	list_obj_del_data(&devices,e,NULL);
	spinlock_unlock(&devices_lock);
	free(e);
	return 0;
}

int devfs_bind(file*fo){
	int r=0;
	devfs_entry*e;
	const file_operations*ops=NULL;
	void*data=NULL;
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(fo->type!=FILE_CHAR&&fo->type!=FILE_BLOCK))RET(EINVAL);
	if(fo->ops)return 0;
	spinlock_lock(&devices_lock);
	e=lookup_rdev_locked(fo->type,fo->rdev);
	if(e)ops=e->ops,data=e->data;
	spinlock_unlock(&devices_lock);
	if(unlikely(!e))RET(ENXIO);
	fo->ops=ops;
	fo->private=data;
	if(fo->ops->open&&unlikely((r=fo->ops->open(fo,data))!=0)){
		fo->ops=NULL;
		fo->private=NULL;
		RET(r);
	}
	return 0;
}

int devtmpfs_init(void){
	int r,first_error=0;
	size_t count=0,i=0;
	file*at=NULL,*mounted=NULL;
	devfs_entry**entries=NULL;
	list_ext*l;
	if(dev_root)return 0;
	if(unlikely((r=devtmpfs_driver_init())!=0&&r!=EEXIST))RET(r);
	if(unlikely((r=file_open(NULL,&at,"/dev",FILE_READ))!=0))RET(r);
	if(unlikely(at->type!=FILE_FOLDER)){
		file_unref(at);
		RET(ENOTDIR);
	}
	if(unlikely((r=filesystem_mount(at,"devtmpfs","devtmpfs",NULL,NULL))!=0)){
		file_unref(at);
		RET(r);
	}
	file_unref(at);
	if(unlikely((r=file_open(NULL,&mounted,"/dev",FILE_READ))!=0))RET(r);
	dev_root=mounted;
	spinlock_lock(&devices_lock);
	if((l=list_first_ext(devices)))do count++;while((l=list_next_ext(l)));
	spinlock_unlock(&devices_lock);
	if(count&&unlikely(!(entries=zalloc(count*sizeof(*entries)))))RET(ENOMEM);
	spinlock_lock(&devices_lock);
	if((l=list_first_ext(devices)))do{
		LIST_DATA_DECLARE(e,l,devfs_entry*);
		if(e&&i<count)entries[i++]=e;
	}while((l=list_next_ext(l)));
	spinlock_unlock(&devices_lock);
	for(i=0;i<count;i++)if(entries[i]&&unlikely((r=populate_one(entries[i]))!=0)){
		if(!first_error)first_error=r;
		log_warn("create /dev/%s failed: %s",entries[i]->name,strerror(r));
	}
	if(entries)free(entries);
	if(unlikely(first_error))RET(first_error);
	log_info("mounted devtmpfs at /dev");
	return 0;
}

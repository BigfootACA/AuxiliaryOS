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
#include<stdio.h>
#include<sys/stat.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/workqueue.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ipc/uevent.h>

#define DEVICES_BUS_PATH "/kernel/devices"

typedef struct devfs_entry{
	char name[FILE_PATH_MAX];
	char target[FILE_PATH_MAX];
	file_type type;
	dev_t rdev;
	mode_t mode;
	const file_operations*ops;
	void*data;
	unsigned binders;
	bool unregistering;
	bool remove_active;
}devfs_entry;

static list_ext*devices=NULL;
static spinlock devices_lock=spinlock_initiator;
static file*dev_root=NULL;

/*
 * Programs that follow disks coming and going, such as a boot manager, watch
 * the Blocks property at /kernel/devices and look at /dev again whenever it
 * moves. It counts block device nodes only: terminals and the like come and
 * go all the time and are nothing to them. A work item sets it: a node may be
 * registered where the bus cannot be waited on, and a burst of nodes moves
 * it a few times rather than once for each.
 */
static uint64_t devices_generation;
static ipcbus_kproperty*devices_property;
static void devices_publish(work_struct*work);
static DECLARE_WORK(devices_work,devices_publish);

static void devices_publish(work_struct*work){
	ipcbus_kproperty*property=__atomic_load_n(&devices_property,__ATOMIC_ACQUIRE);
	ipcbus_writer w;
	const void*data;
	size_t len;
	(void)work;
	if(!property)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,(int64_t)__atomic_load_n(&devices_generation,__ATOMIC_ACQUIRE));
	if(!ipcbus_writer_finish(&w,&data,&len))(void)ipcbus_kproperty_set(property,data,len);
	ipcbus_writer_fini(&w);
}

static void devices_changed(file_type type){
	if(type!=FILE_BLOCK)return;
	__atomic_add_fetch(&devices_generation,1,__ATOMIC_ACQ_REL);
	if(__atomic_load_n(&devices_property,__ATOMIC_ACQUIRE))(void)queue_work(system_wq,&devices_work);
}

static void devices_bus_init(void){
	ipcbus_kproperty*property;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,(int64_t)__atomic_load_n(&devices_generation,__ATOMIC_ACQUIRE));
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))
		r=ipcbus_kproperty_create(DEVICES_BUS_PATH,"Blocks",IPCBUS_PROP_READONLY,data,len,NULL,NULL,&property);
	ipcbus_writer_fini(&w);
	if(r){
		log_error("register %s Blocks failed: %s",DEVICES_BUS_PATH,strerror(r));
		return;
	}
	__atomic_store_n(&devices_property,property,__ATOMIC_RELEASE);
	// a node registered while the property was being made moved the count after it was read
	(void)queue_work(system_wq,&devices_work);
}
REGISTER_TASK_INIT(devices_bus_init);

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

static void devfs_event(devfs_entry*e,const char*action){
	if(!kernel_uevent_listening())return;
	char path[256],name[FILE_NAME_MAX+8],major_value[32],minor_value[32];
	const char*env[]={name,major_value,minor_value};
	if(kobject_bus_path(path,sizeof(path),"/kernel/devnode",e->name))return;
	snprintf(name,sizeof(name),"DEVNAME=%s",e->name);
	snprintf(major_value,sizeof(major_value),"MAJOR=%u",(unsigned)major(e->rdev));
	snprintf(minor_value,sizeof(minor_value),"MINOR=%u",(unsigned)minor(e->rdev));
	(void)kernel_uevent(action,path,e->type==FILE_BLOCK?"block":"char",e->name,"",0,
		env,ARRAY_SIZE(env));
}

size_t devfs_uevent_trigger(void){
	devfs_entry*copy;
	size_t capacity,count;
	for(;;){
		capacity=0;
		spinlock_lock(&devices_lock);
		for(list_ext*l=list_first_ext(devices);l;l=list_next_ext(l))capacity++;
		spinlock_unlock(&devices_lock);
		if(!capacity||capacity>SIZE_MAX/sizeof(*copy))return 0;
		if(!(copy=malloc(capacity*sizeof(*copy))))return 0;
		count=0;
		spinlock_lock(&devices_lock);
		list_ext*l=list_first_ext(devices);
		for(;l&&count<capacity;l=list_next_ext(l)){
			devfs_entry*e=l->data;
			if(!e->unregistering)copy[count++]=*e;
		}
		spinlock_unlock(&devices_lock);
		if(!l)break;
		free(copy);
	}
	for(size_t i=0;i<count;i++){
		devfs_event(&copy[i],"add");
		if(i%32==31)kernel_uevent_flush();
	}
	free(copy);
	return count;
}

static bool valid_device_path(const char*name){
	const char*at=name,*start=name;
	if(!name||!name[0]||name[0]=='/'||strlen(name)>=FILE_PATH_MAX)return false;
	for(;;at++)if(*at=='/'||!*at){
		size_t len=(size_t)(at-start);
		if(!len||(len==1&&start[0]=='.')||(len==2&&start[0]=='.'&&start[1]=='.'))return false;
		if(!*at)return true;
		start=at+1;
	}
}

static int device_parent(const char*name,file**out,const char**leaf){
	char path[FILE_PATH_MAX],*at,*next;
	file*parent,*child=NULL;
	int r;
	if(unlikely(!dev_root||!out||!leaf||!valid_device_path(name)))RET(EINVAL);
	strlcpy(path,name,sizeof(path));
	parent=file_ref(dev_root),at=path;
	while((next=strchr(at,'/'))){
		*next=0;
		r=file_lookup(parent,&child,at,FILE_READ);
		if(r==ENOENT)r=file_mkdir(parent,&child,at,S_IRWXU|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH);
		if(unlikely(r!=0)){
			file_unref(parent);
			return r;
		}
		if(unlikely(child->type!=FILE_FOLDER)){
			file_unref(child),file_unref(parent);
			RET(ENOTDIR);
		}
		file_unref(parent),parent=child,child=NULL,at=next+1;
	}
	/* Return the leaf in the caller's stable copy, not in our stack buffer. */
	*leaf=strrchr(name,'/');
	*leaf=*leaf?*leaf+1:name;
	*out=parent;
	return 0;
}

static int populate_one(devfs_entry*e){
	const char*leaf;
	file*parent=NULL;
	int r;
	if(unlikely(!e||!dev_root))RET(EINVAL);
	if(unlikely((r=device_parent(e->name,&parent,&leaf))!=0))return r;
	if(e->type==FILE_SYMLINK)
		r=file_symlink(parent,NULL,leaf,e->target);
	else if(e->type==FILE_FOLDER)r=file_mkdir(parent,NULL,leaf,e->mode);
	else r=file_mknod(parent,NULL,leaf,e->type,e->mode,e->rdev);
	file_unref(parent);
	return r==EEXIST?0:r;
}

int devfs_register(
	const char*name,file_type type,dev_t rdev,mode_t mode,
	const file_operations*ops,void*data
){
	int r=0;
	devfs_entry*e;
	if(unlikely(!valid_device_path(name)||!ops))RET(EINVAL);
	if(unlikely(type!=FILE_CHAR&&type!=FILE_BLOCK))RET(EINVAL);
	if(unlikely(!(e=zalloc(sizeof(devfs_entry)))))RET(ENOMEM);
	strlcpy(e->name,name,sizeof(e->name));
	e->type=type,e->rdev=rdev,e->mode=mode,e->ops=ops,e->data=data;
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name))r=EEXIST;
	else if(list_obj_add_new(&devices,e)!=0)r=errno?:ENOMEM;
	if(!r)devfs_event(e,"add");
	spinlock_unlock(&devices_lock);
	if(unlikely(r!=0)){
		free(e);
		RET(r);
	}
	if(dev_root&&unlikely((r=populate_one(e))!=0)){
		log_warn("create /dev/%s failed: %s",name,strerror(r));
		spinlock_lock(&devices_lock);
		list_obj_del_data(&devices,e,NULL);
		devfs_event(e,"remove");
		spinlock_unlock(&devices_lock);
		free(e);
		RET(r);
	}
	devices_changed(type);
	return 0;
}

int devfs_unregister(const char*name,file_type type,dev_t rdev){
	devfs_entry*e;
	file*node=NULL;
	int r;
	if(unlikely(!valid_device_path(name)))RET(EINVAL);
	spinlock_lock(&devices_lock);
	e=lookup_name_locked(name);
	if(!e||e->type!=type||e->rdev!=rdev){
		spinlock_unlock(&devices_lock);
		RET(ENODEV);
	}
	if(e->remove_active){
		spinlock_unlock(&devices_lock);
		RET(EBUSY);
	}
	e->unregistering=true;
	if(e->binders){
		spinlock_unlock(&devices_lock);
		RET(EBUSY);
	}
	e->remove_active=true;
	spinlock_unlock(&devices_lock);
	if(dev_root){
		r=file_open(dev_root,&node,name,FILE_READ|FILE_PATH);
		if(r!=ENOENT&&unlikely(r!=0))goto fail;
		if(node){
			r=file_remove(node);
			file_unref(node);
			if(unlikely(r!=0))goto fail;
		}
	}
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name)!=e){
		e->remove_active=false;
		spinlock_unlock(&devices_lock);
		RET(ENODEV);
	}
	list_obj_del_data(&devices,e,NULL);
	devfs_event(e,"remove");
	spinlock_unlock(&devices_lock);
	free(e);
	devices_changed(type);
	return 0;
fail:
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name)==e)
		e->unregistering=false,e->remove_active=false;
	spinlock_unlock(&devices_lock);
	return r;
}

int devfs_symlink(const char*name,const char*target){
	devfs_entry*e;
	int r=0;
	if(unlikely(!valid_device_path(name)||!target||!target[0]||
		strlen(target)>=FILE_PATH_MAX))RET(EINVAL);
	if(unlikely(!(e=zalloc(sizeof(devfs_entry)))))RET(ENOMEM);
	strlcpy(e->name,name,sizeof(e->name));
	strlcpy(e->target,target,sizeof(e->target));
	e->type=FILE_SYMLINK,e->mode=S_IRWXU|S_IRWXG|S_IRWXO;
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name))r=EEXIST;
	else if(list_obj_add_new(&devices,e)!=0)r=errno?:ENOMEM;
	spinlock_unlock(&devices_lock);
	if(unlikely(r!=0))goto fail;
	if(dev_root&&unlikely((r=populate_one(e))!=0)){
		log_warn("create /dev/%s failed: %s",name,strerror(r));
		spinlock_lock(&devices_lock);
		list_obj_del_data(&devices,e,NULL);
		spinlock_unlock(&devices_lock);
		goto fail;
	}
	return 0;
fail:
	free(e);
	RET(r);
}

int devfs_mkdir(const char*name){
	devfs_entry*e;
	int r=0;
	if(unlikely(!valid_device_path(name)))RET(EINVAL);
	spinlock_lock(&devices_lock);
	e=lookup_name_locked(name);
	if(e){
		r=e->type==FILE_FOLDER?0:EEXIST;
		spinlock_unlock(&devices_lock);
		return r;
	}
	if(unlikely(!(e=zalloc(sizeof(devfs_entry))))){
		spinlock_unlock(&devices_lock);
		RET(ENOMEM);
	}
	strlcpy(e->name,name,sizeof(e->name));
	e->type=FILE_FOLDER,e->mode=S_IRWXU|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH;
	if(list_obj_add_new(&devices,e)!=0)r=errno?:ENOMEM;
	spinlock_unlock(&devices_lock);
	if(r){
		free(e);
		RET(r);
	}
	if(dev_root&&unlikely((r=populate_one(e))!=0)){
		log_warn("create /dev/%s failed: %s",name,strerror(r));
		spinlock_lock(&devices_lock);
		list_obj_del_data(&devices,e,NULL);
		spinlock_unlock(&devices_lock);
		free(e);
	}
	return r;
}

static int open_link(const char*name,file**out){
	int r;
	if(unlikely(!dev_root||!name||!out))RET(EINVAL);
	*out=NULL;
	r=file_open(dev_root,out,name,FILE_READ|FILE_PATH|FILE_NOFOLLOW);
	if(unlikely(r!=0))return r;
	if(unlikely((*out)->type!=FILE_SYMLINK)){
		file_unref(*out);
		*out=NULL;
		RET(EINVAL);
	}
	return 0;
}

int devfs_readlink(const char*name,char*target,size_t size,size_t*used){
	file*node=NULL;
	int r;
	if(used)*used=0;
	if(unlikely(!target||!size))RET(EINVAL);
	if(unlikely((r=open_link(name,&node))!=0))return r;
	r=file_readlink(node,target,size,used);
	file_unref(node);
	return r;
}

int devfs_unlink(const char*name,const char*target){
	devfs_entry*e;
	file*node=NULL;
	char current[FILE_PATH_MAX];
	size_t used=0;
	int r;
	if(unlikely(!valid_device_path(name)||!target))RET(EINVAL);
	spinlock_lock(&devices_lock);
	e=lookup_name_locked(name);
	if(!e||e->type!=FILE_SYMLINK||strcmp(e->target,target)){
		spinlock_unlock(&devices_lock);
		RET(ENODEV);
	}
	if(e->remove_active){
		spinlock_unlock(&devices_lock);
		RET(EBUSY);
	}
	e->unregistering=e->remove_active=true;
	spinlock_unlock(&devices_lock);
	if(dev_root){
		if((r=open_link(name,&node))!=0)goto fail;
		if(unlikely((r=file_readlink(node,current,sizeof(current),&used))!=0))goto fail;
		if(unlikely(used>=sizeof(current)))r=ENAMETOOLONG;
		else{
			current[used]=0;
			if(strcmp(current,target))r=ENODEV;
		}
		if(r)goto fail;
		r=file_remove(node);
		file_unref(node),node=NULL;
		if(unlikely(r!=0))goto fail;
	}
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name)!=e){
		e->remove_active=false;
		spinlock_unlock(&devices_lock);
		RET(ENODEV);
	}
	list_obj_del_data(&devices,e,NULL);
	spinlock_unlock(&devices_lock);
	free(e);
	return 0;
fail:
	if(node)file_unref(node);
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name)==e)
		e->unregistering=e->remove_active=false;
	spinlock_unlock(&devices_lock);
	return r;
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
	if(e&&!e->unregistering)e->binders++,ops=e->ops,data=e->data;
	else e=NULL;
	spinlock_unlock(&devices_lock);
	if(unlikely(!e))RET(ENXIO);
	fo->ops=ops;
	fo->private=data;
	if(fo->ops->open&&unlikely((r=fo->ops->open(fo,data))!=0)){
		fo->ops=NULL;
		fo->private=NULL;
	}
	spinlock_lock(&devices_lock);
	WARN_ON(!e->binders);
	if(e->binders)e->binders--;
	spinlock_unlock(&devices_lock);
	return r;
}

int devtmpfs_init(void){
	int r,first_error=0;
	size_t count=0,i=0;
	file*at=NULL,*mounted=NULL;
	devfs_entry**entries=NULL;
	list_ext*l;
	if(dev_root)return 0;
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
	if((l=list_first_ext(devices)))do{
		count++;
	}while((l=list_next_ext(l)));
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

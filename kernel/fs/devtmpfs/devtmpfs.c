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
#include<kernel/fs/devfs-acl.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/fs/tmpfs.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ipc/uevent.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>
#include"devfs-policy.h"
#include<kernel/security/security.h>

#define DEVICES_BUS_PATH "/kernel/devices"

typedef struct devfs_entry{
	void*security;
	char name[FILE_PATH_MAX];
	char target[FILE_PATH_MAX];
	file_type type;
	dev_t rdev;
	mode_t mode;
	mode_t base_mode;
	uid_t uid;
	uid_t base_uid;
	gid_t gid;
	gid_t base_gid;
	const file_operations*ops;
	void*data;
	void*reservation;
	bool reservation_active;
	devfs_acl*acl;
	char class[DEVFS_POLICY_CLASS_MAX];
	char label[DEVFS_POLICY_LABEL_MAX];
	uint64_t policy_generation;
	unsigned refs;
	unsigned binders;
	bool listed;
	bool unregistering;
	bool remove_active;
}devfs_entry;

void*devfs_security_blob(const devfs_entry*entry){return entry->security;}
const char*devfs_entry_name(const devfs_entry*entry){return entry->name;}
dev_t devfs_entry_rdev(const devfs_entry*entry){return entry->rdev;}

static int devfs_entry_init(devfs_entry*entry){
	int r=security_blob_alloc(SECURITY_BLOB_DEVFS,&entry->security);
	return r?r:security_devfs_node_init(entry);
}

static void devfs_entry_free(devfs_entry*entry){
	devfs_acl_retire(entry->acl);
	devfs_acl_put(entry->acl);
	security_devfs_node_free(entry);
	security_blob_free(entry->security);
	free(entry);
}

static list_ext*devices=NULL;
static spinlock devices_lock=spinlock_initiator;
static file*dev_root=NULL;
static bool valid_device_path(const char*name);

extern devfs_acl*devfs_acl_new(void);
static devfs_entry**entry_snapshot(size_t*count);
static void entry_snapshot_free(devfs_entry**entries,size_t count);

static devfs_entry*entry_get_locked(devfs_entry*e){
	if(e)e->refs++;
	return e;
}

static void entry_policy(devfs_entry*e){
	devfs_policy_fields fields;
	e->mode=e->base_mode;
	e->uid=e->base_uid;
	e->gid=e->base_gid;
	devfs_policy_lookup(e->name,&fields);
	if(fields.set_mode)e->mode=fields.generation?fields.mode:e->mode&fields.mode;
	if(fields.set_uid)e->uid=fields.uid;
	if(fields.set_gid)e->gid=fields.gid;
	strlcpy(e->class,fields.class,sizeof(e->class));
	strlcpy(e->label,fields.label,sizeof(e->label));
	e->policy_generation=fields.generation;
}

static int entry_apply_node(devfs_entry*e){
	file*node=devfs_acl_node_ref(e->acl);
	int r=0;
	if(!node)return 0;
	if(!(r=file_chown(node,e->uid,e->gid)))r=file_chmod(node,e->mode);
	file_unref(node);
	return r;
}

int devtmpfs_policy_reapply(void){
	devfs_entry**entries;
	size_t count=0;
	int first_error=0,r;
	entries=entry_snapshot(&count);
	if(count&&!entries)return ENOMEM;
	for(size_t i=0;i<count;i++){
		devfs_entry*e=entries[i];
		spinlock_lock(&devices_lock);
		if(!e->listed||e->unregistering){
			spinlock_unlock(&devices_lock);
			continue;
		}
		entry_policy(e);
		spinlock_unlock(&devices_lock);
		if((r=entry_apply_node(e))&&!first_error)first_error=r;
	}
	entry_snapshot_free(entries,count);
	return first_error;
}

typedef struct policy_node_copy{
	char path[FILE_NAME_MAX];
	char class[DEVFS_POLICY_CLASS_MAX];
	char label[DEVFS_POLICY_LABEL_MAX];
	mode_t mode;
	uid_t uid;
	gid_t gid;
}policy_node_copy;

int devtmpfs_policy_nodes_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	devfs_entry**entries;
	policy_node_copy*copy;
	size_t count=0,total=0;
	uint64_t generation=devfs_policy_generation();
	int n;
	(void)read;
	(void)priv;
	entries=entry_snapshot(&count);
	if(count&&!entries)return ENOMEM;
	if(!(copy=zalloc(count*sizeof(*copy)))){
		entry_snapshot_free(entries,count);
		return ENOMEM;
	}
	for(size_t i=0;i<count;i++){
		devfs_entry*e=entries[i];
		spinlock_lock(&devices_lock);
		if(e->listed&&(e->type==FILE_CHAR||e->type==FILE_BLOCK)){
			n=snprintf(copy[total].path,sizeof(copy[total].path),"/dev/%s",e->name);
			if(n>0&&(size_t)n<sizeof(copy[total].path)){
				copy[total].mode=e->mode;
				copy[total].uid=e->uid;
				copy[total].gid=e->gid;
				strlcpy(copy[total].class,e->class,sizeof(copy[total].class));
				strlcpy(copy[total].label,e->label,sizeof(copy[total].label));
				total++;
			}
		}
		spinlock_unlock(&devices_lock);
	}
	entry_snapshot_free(entries,count);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,generation);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,total);
	ipcbus_write_key(w,"devices");ipcbus_write_array_begin(w);
	for(size_t i=0;i<total;i++){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"path");ipcbus_write_string(w,copy[i].path);
		ipcbus_write_key(w,"mode");ipcbus_write_int(w,copy[i].mode);
		ipcbus_write_key(w,"uid");ipcbus_write_int(w,copy[i].uid);
		ipcbus_write_key(w,"gid");ipcbus_write_int(w,copy[i].gid);
		ipcbus_write_key(w,"class");ipcbus_write_string(w,copy[i].class);
		ipcbus_write_key(w,"label");ipcbus_write_string(w,copy[i].label);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	free(copy);
	return 0;
}

static void entry_put(devfs_entry*e){
	bool free_entry;
	if(!e)return;
	spinlock_lock(&devices_lock);
	free_entry=!--e->refs;
	spinlock_unlock(&devices_lock);
	if(free_entry)devfs_entry_free(e);
}

static devfs_entry**entry_snapshot(size_t*count){
	devfs_entry**entries=NULL;
	size_t capacity=0,used=0;
	list_ext*l;
	spinlock_lock(&devices_lock);
	if((l=list_first_ext(devices)))do{
		capacity++;
	}while((l=list_next_ext(l)));
	spinlock_unlock(&devices_lock);
	if(!capacity){
		*count=0;
		return NULL;
	}
	*count=capacity;
	if(unlikely(!(entries=zalloc(capacity*sizeof(*entries)))))return NULL;
	spinlock_lock(&devices_lock);
	if((l=list_first_ext(devices)))do{
		LIST_DATA_DECLARE(e,l,devfs_entry*);
		if(e&&used<capacity)entries[used++]=entry_get_locked(e);
	}while((l=list_next_ext(l)));
	spinlock_unlock(&devices_lock);
	*count=used;
	return entries;
}

static void entry_snapshot_free(devfs_entry**entries,size_t count){
	size_t i;
	if(!entries)return;
	for(i=0;i<count;i++)entry_put(entries[i]);
	free(entries);
}

#ifdef CONFIG_SELFTEST
int devtmpfs_test_snapshot(int(*visit)(devfs_entry*,void*),void*data);
unsigned devtmpfs_test_entry_refs(devfs_entry*e);
const char*devtmpfs_test_entry_name(devfs_entry*e);

int devtmpfs_test_snapshot(int(*visit)(devfs_entry*,void*),void*data){
	devfs_entry**entries;
	size_t count=0,i;
	int r=0;
	if(!visit)return EINVAL;
	if(!(entries=entry_snapshot(&count))&&count)return ENOMEM;
	for(i=0;i<count;i++)if(!r)r=visit(entries[i],data);
	entry_snapshot_free(entries,count);
	return r;
}

unsigned devtmpfs_test_entry_refs(devfs_entry*e){
	unsigned refs=0;
	if(!e)return 0;
	spinlock_lock(&devices_lock);
	refs=e->refs;
	spinlock_unlock(&devices_lock);
	return refs;
}

const char*devtmpfs_test_entry_name(devfs_entry*e){
	return e?e->name:NULL;
}
#endif

typedef enum devfs_operation{
	DEVFS_REGISTER,DEVFS_UNREGISTER,DEVFS_UNREGISTER_BATCH,DEVFS_MKDIR,DEVFS_SYMLINK,DEVFS_UNLINK,
}devfs_operation;

typedef struct devfs_request{
	work_struct work;
	wait_queue wait;
	devfs_operation operation;
	const char*name;
	const char*target;
	file_type type;
	dev_t rdev;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	const file_operations*ops;
	void*data;
	const devfs_unregister_item*items;
	const devfs_register_item*adds;
	size_t count;
	size_t added;
	void(*publish)(void*);
	bool done;
	int result;
}devfs_request;

static spinlock requests_lock=spinlock_initiator;
static workqueue*devfs_wq;

static void devfs_worker_init(void){
	devfs_wq=alloc_ordered_workqueue("devtmpfs",0);
	if(!devfs_wq)log_error("cannot create the device-node worker");
}
REGISTER_TASK_INIT(devfs_worker_init);

static bool devfs_user_context(void){
	task*caller=task_current();
	return caller && (caller->mm || caller->euid);
}

static void devfs_request_work(work_struct*work){
	devfs_request*request=container_of(work,devfs_request,work);
	int result=EINVAL;
	switch(request->operation){
	case DEVFS_REGISTER:
		result=devfs_register_owned(request->name,request->type,request->rdev,
			request->mode,request->ops,request->data,request->uid,request->gid);
		break;
	case DEVFS_UNREGISTER:
		result=devfs_unregister_reserved(request->name,request->type,request->rdev,request->data);
		break;
	case DEVFS_UNREGISTER_BATCH:
		result=devfs_replace_batch(request->items,request->count,request->adds,
			request->added,request->data,request->publish);
		break;
	case DEVFS_MKDIR:result=devfs_mkdir(request->name);break;
	case DEVFS_SYMLINK:result=devfs_symlink(request->name,request->target);break;
	case DEVFS_UNLINK:result=devfs_unlink(request->name,request->target);break;
	}
	spinlock_lock(&requests_lock);
	request->result=result;
	request->done=true;
	(void)wait_queue_wake_all(&request->wait);
	spinlock_unlock(&requests_lock);
}

static int devfs_submit(devfs_request*request){
	int result;
	if(!devfs_wq)return EAGAIN;
	INIT_WORK(&request->work,devfs_request_work);
	request->wait=(wait_queue)wait_queue_initiator("devfs-request");
	if(!queue_work(devfs_wq,&request->work))return EBUSY;
	spinlock_lock(&requests_lock);
	while(!request->done)
		(void)wait_queue_wait_guarded_uninterruptible(&request->wait,&requests_lock);
	result=request->result;
	spinlock_unlock(&requests_lock);
	return result;
}

static int devices_blocks_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;
	(void)priv;
	return ipcbus_write_int(w,blk_registry_generation());
}

static void devices_bus_init(void){
	ipcbus_kproperty*property;
	int r;
	r=ipcbus_kproperty_create_lazy(DEVICES_BUS_PATH,"Blocks",IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,
		NULL,devices_blocks_read,NULL,&property);
	if(r){
		log_error("register %s Blocks failed: %s",DEVICES_BUS_PATH,strerror(r));
		return;
	}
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

int devfs_check_name(const char*name){
	int r;
	if(!valid_device_path(name))return EINVAL;
	spinlock_lock(&devices_lock);
	r=lookup_name_locked(name)?EEXIST:0;
	spinlock_unlock(&devices_lock);
	return r;
}

devfs_acl*devfs_acl_find(const char*name){
	devfs_acl*acl=NULL;
	devfs_entry*e;
	if(!name)return NULL;
	spinlock_lock(&devices_lock);
	e=lookup_name_locked(name);
	if(e&&!e->unregistering)acl=devfs_acl_get(e->acl);
	spinlock_unlock(&devices_lock);
	return acl;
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

bool devfs_node_name(size_t index,char*name,size_t size){
	bool found=false;
	spinlock_lock(&devices_lock);
	for(list_ext*l=list_first_ext(devices);l;l=list_next_ext(l)){
		devfs_entry*e=l->data;
		if(e->unregistering||index--)continue;
		strlcpy(name,e->name,size);
		found=true;
		break;
	}
	spinlock_unlock(&devices_lock);
	return found;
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
	else{
		file*node=NULL;
		r=file_mknod(parent,&node,leaf,e->type,0,e->rdev);
		if(!r){
			if(!(r=file_chown(node,e->uid,e->gid)))r=file_chmod(node,e->mode);
			if(!r)r=devfs_acl_attach(e->acl,node);
			if(r)(void)file_remove(node);
			file_unref(node);
		}
	}
	file_unref(parent);
	return r==EEXIST?0:r;
}

int devfs_register(
	const char*name,file_type type,dev_t rdev,mode_t mode,
	const file_operations*ops,void*data
){
	return devfs_register_owned(name,type,rdev,mode,ops,data,0,0);
}

int devfs_register_owned(
	const char*name,file_type type,dev_t rdev,mode_t mode,
	const file_operations*ops,void*data,uid_t uid,gid_t gid
){
	int r=0;
	devfs_entry*e;
	if(devfs_user_context()){
		devfs_request request={.operation=DEVFS_REGISTER,.name=name,.type=type,
			.rdev=rdev,.mode=mode,.ops=ops,.data=data,.uid=uid,.gid=gid};
		return devfs_submit(&request);
	}
	if(unlikely(!valid_device_path(name)||!ops))RET(EINVAL);
	if(unlikely(type!=FILE_CHAR&&type!=FILE_BLOCK))RET(EINVAL);
	if(unlikely(!(e=zalloc(sizeof(devfs_entry)))))RET(ENOMEM);
	if(unlikely(!(e->acl=devfs_acl_new()))){
		free(e);
		RET(ENOMEM);
	}
	e->refs=1;
	strlcpy(e->name,name,sizeof(e->name));
	e->type=type,e->rdev=rdev,e->mode=mode,e->ops=ops,e->data=data;
	e->uid=uid,e->gid=gid;
	e->base_mode=mode,e->base_uid=uid,e->base_gid=gid;
	entry_policy(e);
	if((r=devfs_entry_init(e))){devfs_entry_free(e);return r;}
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name))r=EEXIST;
	else if(list_obj_add_new(&devices,e)!=0)r=errno?:ENOMEM;
	if(!r)e->listed=true,devfs_event(e,"add");
	spinlock_unlock(&devices_lock);
	if(unlikely(r!=0)){
		entry_put(e);
		RET(r);
	}
	if(dev_root&&unlikely((r=populate_one(e))!=0)){
		log_warn("create /dev/%s failed: %s",name,strerror(r));
		spinlock_lock(&devices_lock);
		list_obj_del_data(&devices,e,NULL);
		e->listed=false;
		devfs_event(e,"remove");
		spinlock_unlock(&devices_lock);
		entry_put(e);
		RET(r);
	}
	if(e->policy_generation!=devfs_policy_generation()){
		spinlock_lock(&devices_lock);
		if(e->listed&&!e->unregistering)entry_policy(e);
		spinlock_unlock(&devices_lock);
		(void)entry_apply_node(e);
	}
	return 0;
}

int devfs_reserve_unregister(const char*name,file_type type,dev_t rdev,void*owner){
	devfs_entry*e;
	int r=0;
	if(!valid_device_path(name)||!owner)return EINVAL;
	spinlock_lock(&devices_lock);
	e=lookup_name_locked(name);
	if(!e||e->type!=type||e->rdev!=rdev)r=ENODEV;
	else if(e->remove_active||e->unregistering||e->binders)r=EBUSY;
	else e->reservation=owner,e->unregistering=e->remove_active=true;
	spinlock_unlock(&devices_lock);
	return r;
}

int devfs_cancel_unregister(const char*name,file_type type,dev_t rdev,void*owner){
	devfs_entry*e;
	int r=0;
	if(!valid_device_path(name)||!owner)return EINVAL;
	spinlock_lock(&devices_lock);
	e=lookup_name_locked(name);
	if(!e||e->type!=type||e->rdev!=rdev)r=ENODEV;
	else if(e->reservation!=owner||e->reservation_active)r=EBUSY;
	else e->reservation=NULL,e->unregistering=e->remove_active=false;
	spinlock_unlock(&devices_lock);
	return r;
}

int devfs_unregister(const char*name,file_type type,dev_t rdev){
	return devfs_unregister_reserved(name,type,rdev,NULL);
}

int devfs_unregister_reserved(const char*name,file_type type,dev_t rdev,void*owner){
	devfs_entry*e;
	file*node=NULL;
	int r;
	if(devfs_user_context()){
		devfs_request request={.operation=DEVFS_UNREGISTER,.name=name,.type=type,.rdev=rdev,.data=owner};
		return devfs_submit(&request);
	}
	if(unlikely(!valid_device_path(name)))RET(EINVAL);
	spinlock_lock(&devices_lock);
	e=lookup_name_locked(name);
	if(!e||e->type!=type||e->rdev!=rdev){
		spinlock_unlock(&devices_lock);
		RET(ENODEV);
	}
	if((owner&&(e->reservation!=owner||e->reservation_active))||(!owner&&e->remove_active)){
		spinlock_unlock(&devices_lock);
		RET(EBUSY);
	}
	e->unregistering=true;
	if(e->binders){
		spinlock_unlock(&devices_lock);
		RET(EBUSY);
	}
	if(owner)e->reservation_active=true;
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
	devfs_acl_retire(e->acl);
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name)!=e){
		e->remove_active=false;
		spinlock_unlock(&devices_lock);
		RET(ENODEV);
	}
	list_obj_del_data(&devices,e,NULL);
	e->listed=false;
	devfs_event(e,"remove");
	spinlock_unlock(&devices_lock);
	entry_put(e);
	return 0;
fail:
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name)==e){
		if(owner)e->reservation_active=false;
		else e->unregistering=false,e->remove_active=false;
	}
	spinlock_unlock(&devices_lock);
	return r;
}

typedef struct devfs_batch_entry{
	devfs_entry*entry;
	file*node;
}devfs_batch_entry;

#ifdef CONFIG_FULL_SELFTEST
static char batch_policy_test_owner;
static int batch_policy_test_load(void);
#endif

int devfs_replace_batch(const devfs_unregister_item*items,size_t count,
	const devfs_register_item*adds,size_t added,void*owner,void(*publish)(void*)){
	devfs_batch_entry*batch=NULL;
	devfs_entry**fresh=NULL;
	tmpfs_device_spec*specs=NULL;
	file**nodes=NULL;
	size_t marked=0,staged=0;
	int r=0;
	if((count&&!items)||(added&&!adds)||(!count&&!added)||!owner)return EINVAL;
	if(devfs_user_context()){
		devfs_request request={.operation=DEVFS_UNREGISTER_BATCH,.items=items,.count=count,
			.adds=adds,.added=added,.publish=publish,.data=owner};
		return devfs_submit(&request);
	}
	if((count&&(!(batch=calloc(count,sizeof(*batch)))||!(nodes=calloc(count,sizeof(*nodes)))))||
	   (added&&(!(fresh=calloc(added,sizeof(*fresh)))||!(specs=calloc(added,sizeof(*specs)))))){
		r=ENOMEM;goto out;
	}
	for(size_t i=0;i<added;i++){
		const devfs_register_item*item=&adds[i];
		devfs_entry*entry;
		if(!valid_device_path(item->name)||strchr(item->name,'/')||!item->ops||
		   (item->type!=FILE_BLOCK&&item->type!=FILE_CHAR)){r=EINVAL;goto out;}
		if(!(entry=fresh[i]=zalloc(sizeof(*entry)))){r=ENOMEM;goto out;}
		entry->refs=1;
		strlcpy(entry->name,item->name,sizeof(entry->name));
		entry->type=item->type,entry->rdev=item->rdev,entry->mode=item->mode;
		entry->base_mode=item->mode,entry->base_uid=item->uid,entry->base_gid=item->gid;
		if(!(entry->acl=devfs_acl_new())){r=ENOMEM;goto out;}
		entry_policy(entry);
		entry->ops=item->ops,entry->data=item->data;
		entry->unregistering=entry->remove_active=true;
		if((r=devfs_entry_init(entry)))goto out;
	}
#ifdef CONFIG_FULL_SELFTEST
	if(owner==&batch_policy_test_owner&&(r=batch_policy_test_load()))goto out;
#endif
	/* Keep the prepared metadata current until the new entries are listed. */
	devfs_policy_lock();
	for(size_t i=0;i<added;i++){
		devfs_entry*entry=fresh[i];
		entry_policy(entry);
		specs[i]=(tmpfs_device_spec){
			entry->name,entry->type,entry->mode,entry->rdev,entry->uid,entry->gid
		};
	}
	if((r=filesystem_mount_path_begin()))goto unlock_policy;
	spinlock_lock(&devices_lock);
	for(size_t i=0;i<count;i++){
		devfs_entry*entry;
		if(!valid_device_path(items[i].name)){r=EINVAL;break;}
		entry=lookup_name_locked(items[i].name);
		if(!entry||entry->type!=items[i].type||entry->rdev!=items[i].rdev){r=ENODEV;break;}
		if(entry->reservation!=owner||entry->reservation_active){r=EBUSY;break;}
		for(size_t j=0;j<i;j++)if(batch[j].entry==entry){r=EINVAL;break;}
		if(r)break;
		batch[i].entry=entry;
	}
	if(!r)for(marked=0;marked<count;marked++)batch[marked].entry->reservation_active=true;
	for(;!r&&staged<added;staged++){
		devfs_entry*entry=fresh[staged];
		devfs_entry*name=lookup_name_locked(entry->name);
		devfs_entry*dev=lookup_rdev_locked(entry->type,entry->rdev);
		if((name&&name->reservation!=owner)||(dev&&dev->reservation!=owner)){
			r=EEXIST;break;
		}
		for(size_t j=0;j<staged;j++)
			if(!strcmp(entry->name,fresh[j]->name)||
			   (entry->type==fresh[j]->type&&entry->rdev==fresh[j]->rdev)){r=EEXIST;break;}
		if(r)break;
		if(list_obj_add_new(&devices,entry)!=0){r=errno?:ENOMEM;break;}
	}
	spinlock_unlock(&devices_lock);
	if(r)goto restore;
	if(dev_root)for(size_t i=0;i<count;i++){
		devfs_entry*entry=batch[i].entry;
		r=file_open(dev_root,&batch[i].node,entry->name,FILE_READ|FILE_PATH);
		if(r)goto restore;
		if(batch[i].node->type!=entry->type||batch[i].node->rdev!=entry->rdev||
		   batch[i].node->alias_of||batch[i].node->fs!=dev_root->fs){r=EBUSY;goto restore;}
		nodes[i]=batch[i].node;
	}
	if(dev_root&&(r=tmpfs_replace_devices_atomic(dev_root,nodes,count,specs,added)))goto restore;
	if(dev_root)for(size_t i=0;i<added;i++){
		file*node=NULL;
		if(!file_open(dev_root,&node,fresh[i]->name,FILE_PATH)){
			(void)devfs_acl_attach(fresh[i]->acl,node);
			file_unref(node);
		}
	}
	spinlock_lock(&devices_lock);
	if(publish)publish(owner);
	for(size_t i=0;i<count;i++){
		list_obj_del_data(&devices,batch[i].entry,NULL);
		batch[i].entry->listed=false;
		devfs_event(batch[i].entry,"remove");
	}
	for(size_t i=0;i<added;i++){
		fresh[i]->unregistering=fresh[i]->remove_active=false;
		fresh[i]->listed=true;
		devfs_event(fresh[i],"add");
		fresh[i]=NULL;
	}
	spinlock_unlock(&devices_lock);
	for(size_t i=0;i<count;i++){
		devfs_acl_retire(batch[i].entry->acl);
		entry_put(batch[i].entry);
	}
	marked=0;
	goto unlock;
restore:
	spinlock_lock(&devices_lock);
	for(size_t i=0;i<staged;i++)list_obj_del_data(&devices,fresh[i],NULL);
	for(size_t i=0;i<marked;i++)batch[i].entry->reservation_active=false;
	spinlock_unlock(&devices_lock);
unlock:
	filesystem_mount_path_end();
unlock_policy:
	devfs_policy_unlock();
out:
	if(batch)for(size_t i=0;i<count;i++)if(batch[i].node)file_unref(batch[i].node);
	if(fresh)for(size_t i=0;i<added;i++)entry_put(fresh[i]);
	free(specs);
	free(fresh);
	free(nodes);
	free(batch);
	return r;
}

int devfs_unregister_batch(const devfs_unregister_item*items,size_t count,void*owner){
	return devfs_replace_batch(items,count,NULL,0,owner,NULL);
}

#ifdef CONFIG_FULL_SELFTEST
static int batch_policy_test_load(void){
	const char rules[]="/dev/devtmpfs-batch-test 0400 0 root device_t device\n";
	return devfs_policy_load(rules,sizeof(rules)-1);
}

static int batch_policy_test_reload(void){
	const char rules[]="/dev/devtmpfs-batch-test 0440 0 root device_t device\n";
	return devfs_policy_load(rules,sizeof(rules)-1);
}

static int batch_policy_test_mode(file*node,mode_t expected){
	file_perm perm;
	int r=file_get_perm(node,&perm);
	if(r)return r;
	log_info("devtmpfs batch policy: mode %04o, expected %04o",perm.mode&07777,expected);
	if((perm.mode&07777)!=expected)r=EIO;
	file_perm_fini(&perm);
	return r;
}

static int devfs_batch_policy_test(void){
	static const file_operations ops;
	const devfs_register_item add={
		.name="devtmpfs-batch-test",.type=FILE_CHAR,
		.rdev=makedev(511,252),.mode=0600,.ops=&ops,
	};
	file*node=NULL;
	int r,cleanup;
	if(!dev_root)return ENODEV;
	r=devfs_replace_batch(NULL,0,&add,1,&batch_policy_test_owner,NULL);
	if(r)return r;
	r=file_open(dev_root,&node,add.name,FILE_PATH);
	if(!r)r=batch_policy_test_mode(node,0400);
	/* A load after publication reapplies to the nodes the batch created. */
	if(!r)r=batch_policy_test_reload();
	if(!r)r=batch_policy_test_mode(node,0440);
	if(node)file_unref(node);
	cleanup=devfs_unregister(add.name,add.type,add.rdev);
	return r?:cleanup;
}
REGISTER_DRIVER_SELFTEST(devfs_batch_policy,"devfs-batch-policy",
	"device batch uses current policy",devfs_batch_policy_test,SELFTEST_EXPLICIT);
#endif

int devfs_symlink(const char*name,const char*target){
	devfs_entry*e;
	int r=0;
	if(devfs_user_context()){
		devfs_request request={.operation=DEVFS_SYMLINK,.name=name,.target=target};
		return devfs_submit(&request);
	}
	if(unlikely(!valid_device_path(name)||!target||!target[0]||
		strlen(target)>=FILE_PATH_MAX))RET(EINVAL);
	if(unlikely(!(e=zalloc(sizeof(devfs_entry)))))RET(ENOMEM);
	e->refs=1;
	strlcpy(e->name,name,sizeof(e->name));
	strlcpy(e->target,target,sizeof(e->target));
	e->type=FILE_SYMLINK,e->mode=S_IRWXU|S_IRWXG|S_IRWXO;
	if((r=devfs_entry_init(e)))goto fail;
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name))r=EEXIST;
	else if(list_obj_add_new(&devices,e)!=0)r=errno?:ENOMEM;
	if(!r)e->listed=true;
	spinlock_unlock(&devices_lock);
	if(unlikely(r!=0))goto fail;
	if(dev_root&&unlikely((r=populate_one(e))!=0)){
		log_warn("create /dev/%s failed: %s",name,strerror(r));
		spinlock_lock(&devices_lock);
		list_obj_del_data(&devices,e,NULL);
		e->listed=false;
		spinlock_unlock(&devices_lock);
		goto fail;
	}
	return 0;
fail:
	entry_put(e);
	RET(r);
}

int devfs_mkdir(const char*name){
	devfs_entry*e;
	int r=0;
	if(devfs_user_context()){
		devfs_request request={.operation=DEVFS_MKDIR,.name=name};
		return devfs_submit(&request);
	}
	if(unlikely(!valid_device_path(name)))RET(EINVAL);
	spinlock_lock(&devices_lock);
	e=lookup_name_locked(name);
	if(e){
		r=e->type==FILE_FOLDER?0:EEXIST;
		spinlock_unlock(&devices_lock);
		return r;
	}
	spinlock_unlock(&devices_lock);
	if(unlikely(!(e=zalloc(sizeof(devfs_entry)))))RET(ENOMEM);
	e->refs=1;
	strlcpy(e->name,name,sizeof(e->name));
	e->type=FILE_FOLDER,e->mode=S_IRWXU|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH;
	if((r=devfs_entry_init(e))){devfs_entry_free(e);return r;}
	spinlock_lock(&devices_lock);
	devfs_entry*existing=lookup_name_locked(name);
	if(existing)r=existing->type==FILE_FOLDER?0:EEXIST;
	else if(list_obj_add_new(&devices,e)!=0)r=errno?:ENOMEM;
	if(!r&&!existing)e->listed=true;
	spinlock_unlock(&devices_lock);
	if(r||existing){
		entry_put(e);
		return r;
	}
	if(dev_root&&unlikely((r=populate_one(e))!=0)){
		log_warn("create /dev/%s failed: %s",name,strerror(r));
		spinlock_lock(&devices_lock);
		list_obj_del_data(&devices,e,NULL);
		e->listed=false;
		spinlock_unlock(&devices_lock);
		entry_put(e);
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
	if(devfs_user_context()){
		devfs_request request={.operation=DEVFS_UNLINK,.name=name,.target=target};
		return devfs_submit(&request);
	}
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
	devfs_acl_retire(e->acl);
	spinlock_lock(&devices_lock);
	if(lookup_name_locked(name)!=e){
		e->remove_active=false;
		spinlock_unlock(&devices_lock);
		RET(ENODEV);
	}
	list_obj_del_data(&devices,e,NULL);
	e->listed=false;
	spinlock_unlock(&devices_lock);
	entry_put(e);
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
	if(!(r=security_device_open(fo,e))){
		fo->ops=ops;
		fo->private=data;
		if(ops->open&&unlikely((r=ops->open(fo,data))!=0)){
			fo->ops=NULL;
			fo->private=NULL;
		}
	}
	spinlock_lock(&devices_lock);
	WARN_ON(!e->binders);
	if(e->binders)e->binders--;
	spinlock_unlock(&devices_lock);
	return r;
}

/*
 * The node's own owners and mode, looked up as they stand now rather than as
 * they were registered, so a device given to a user by a login counts for that
 * user and a node taken back counts for nobody. The registry says which node
 * this is; a device on its way out has no node to ask.
 */
int devfs_permission(file_type type,dev_t rdev,const struct perm_cred*cred,uint32_t want){
	char name[FILE_PATH_MAX];
	devfs_entry*e;
	file*node=NULL;
	int r;
	if(unlikely(!cred))RET(EINVAL);
	if(unlikely(type!=FILE_CHAR&&type!=FILE_BLOCK))RET(EINVAL);
	spinlock_lock(&devices_lock);
	e=lookup_rdev_locked(type,rdev);
	if(!e||e->unregistering)e=NULL;
	else strlcpy(name,e->name,sizeof(name));
	spinlock_unlock(&devices_lock);
	if(unlikely(!e))RET(ENXIO);
	if(unlikely(!dev_root))RET(ENODEV);
	if(unlikely((r=file_open(dev_root,&node,name,FILE_READ|FILE_PATH))!=0))
		RET(r==ENOENT?ENXIO:r);
	r=file_permission_cred(node,cred,want);
	file_unref(node);
	RET(r);
}

int devtmpfs_init(void){
	int r,first_error=0;
	size_t count=0,i=0;
	file*at=NULL,*mounted=NULL;
	devfs_entry**entries=NULL;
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
	entries=entry_snapshot(&count);
	if(count&&unlikely(!entries))RET(ENOMEM);
	for(i=0;i<count;i++)if(entries[i]&&unlikely((r=populate_one(entries[i]))!=0)){
		if(!first_error)first_error=r;
		log_warn("create /dev/%s failed: %s",entries[i]->name,strerror(r));
	}
	entry_snapshot_free(entries,count);
	if(unlikely(first_error))RET(first_error);
	log_info("mounted devtmpfs at /dev");
	if((r=devfs_policy_bus_init())!=0)
		log_error("register device policy failed: %s",strerror(r));
	return 0;
}

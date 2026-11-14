// SPDX-License-Identifier: GPL-2.0-or-later
/* FUSE connections and control state on ipcbus. */

#define TAG "fuse-ipcbus"
#include<kernel/ns/capable.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/task/sync.h>
#include"fuse-private.h"

#define FUSE_BUS_PATH "/kernel/fs/fuse"
#define FUSE_PATH_MAX 160U

struct fuse_object{
	uint64_t id;
	uint32_t owner_uid;
	spinlock lock;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t generation;
	uint64_t sequence;
	char path[FUSE_PATH_MAX];
	ipcbus_kproperty*info;
	ipcbus_kproperty*state;
	ipcbus_kproperty*limits;
	ipcbus_kproperty*capabilities;
	ipcbus_kchannel*changed;
	ipcbus_kmethod*abort;
	bool removed;
};

static mutex fuse_root_lock=mutex_initiator("fuse-ipcbus-root");
static spinlock fuse_publish_lock=spinlock_initiator;
static ipcbus_collection fuse_root;
static bool fuse_root_ready;

static int fuse_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&fuse_root_lock);
	if(!fuse_root_ready){
		if(!(r=ipcbus_collection_init(&fuse_root,FUSE_BUS_PATH)))
			fuse_root_ready=true;
	}
	mutex_unlock(&fuse_root_lock);
	return r;
}

static struct fuse_object*fuse_object_get(void**slot){
	struct fuse_object*object;
	uintn_t flags;
	if(!slot)return NULL;
	flags=spinlock_lock_irqsave(&fuse_publish_lock);
	object=__atomic_load_n(slot,__ATOMIC_ACQUIRE);
	if(!object){spinlock_unlock_irqrestore(&fuse_publish_lock,flags);return NULL;}
	spinlock_lock(&object->ref_lock);
	if(object->removed){
		spinlock_unlock(&object->ref_lock);
		spinlock_unlock_irqrestore(&fuse_publish_lock,flags);
		return NULL;
	}
	object->refs++;
	spinlock_unlock(&object->ref_lock);
	spinlock_unlock_irqrestore(&fuse_publish_lock,flags);
	return object;
}

static void fuse_object_put(struct fuse_object*object){
	bool wake=false,free_object=false;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->ref_lock);
	if(wake)wait_queue_wake_all(&object->refs_wait);
	if(free_object)free(object);
}

static void fuse_object_wait(struct fuse_object*object){
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,
			&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
}

static void fuse_object_info(struct fuse_object*object,
	fuse_connection_info*info){
	if(fuse_connection_info_get(object->id,info))
		memzero(info,sizeof(*info));
}

static int fuse_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct fuse_object*object=priv;
	fuse_connection_info info;
	char mountpoint[FILE_PATH_MAX];
	size_t mounts;
	(void)read;
	fuse_object_info(object,&info);
	mounts=fuse_connection_mountpoint(object->id,mountpoint,sizeof(mountpoint));
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"connection");
	ipcbus_write_int(w,MIN(object->id,(uint64_t)INT64_MAX));
	ipcbus_write_key(w,"mounts");ipcbus_write_array_begin(w);
	if(mounts)ipcbus_write_string(w,mountpoint);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"owner_uid");ipcbus_write_int(w,object->owner_uid);
	ipcbus_write_map_end(w);
	return w->error;
}

static int fuse_state_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct fuse_object*object=priv;
	fuse_connection_info info;
	(void)read;
	fuse_object_info(object,&info);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"connected");ipcbus_write_bool(w,info.connected);
	ipcbus_write_key(w,"aborted");ipcbus_write_bool(w,info.aborted);
	ipcbus_write_key(w,"waiting");ipcbus_write_int(w,info.pending);
	ipcbus_write_key(w,"max_background");
	ipcbus_write_int(w,info.max_background);
	ipcbus_write_key(w,"congestion_threshold");
	ipcbus_write_int(w,info.congestion_threshold);
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,MIN(__atomic_load_n(&object->generation,
		__ATOMIC_ACQUIRE),(uint64_t)INT64_MAX));
	ipcbus_write_map_end(w);
	return w->error;
}

static int fuse_limits_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct fuse_object*object=priv;
	uint32_t max_background=0,threshold=0;
	int r;
	(void)read;
	if((r=fuse_connection_limits_get(object->id,&max_background,&threshold)))
		return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"max_background");
	ipcbus_write_int(w,max_background);
	ipcbus_write_key(w,"congestion_threshold");
	ipcbus_write_int(w,threshold);
	ipcbus_write_map_end(w);
	return w->error;
}

static int fuse_capabilities_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"attach");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"abort");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"max_background");ipcbus_write_int(w,1024);
	ipcbus_write_key(w,"max_request_bytes");ipcbus_write_int(w,65536);
	ipcbus_write_key(w,"transport");
	ipcbus_write_string(w,"/dev/fuse");
	ipcbus_write_map_end(w);
	return w->error;
}

static int fuse_limits_review(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,void*priv){
	struct fuse_object*object=priv;
	ipcbus_view max_view=ipcbus_view_get(value,"max_background");
	ipcbus_view threshold_view=ipcbus_view_get(value,"congestion_threshold");
	int64_t max_background,threshold;
	size_t i;
	int r;
	(void)prop;(void)sender;
	if(!value.at||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(i=0;i<ipcbus_view_count(value);i++){
		const char*key=ipcbus_view_key_at(value,i,NULL);
		if(!key||(strcmp(key,"max_background")&&
		   strcmp(key,"congestion_threshold")))return -EINVAL;
	}
	if(!ipcbus_view_int(max_view,&max_background)||
	   !ipcbus_view_int(threshold_view,&threshold))return -EINVAL;
	if(max_background<1||max_background>1024||threshold<0||
	   threshold>max_background)return -EINVAL;
	if((r=fuse_connection_limits_set(object->id,(uint32_t)max_background,
	   (uint32_t)threshold)))return -r;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	return 0;
}

static int fuse_abort_call(ipcbus_kcall*call,void*priv){
	struct fuse_object*object=priv;
	uid_t uid=0;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid!=object->owner_uid&&!ipcbus_kcall_capable(call,NS_CAP_SYS_ADMIN))return -EACCES;
	if((r=fuse_connection_abort_by_id(object->id)))return -r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

void fuse_ipcbus_connection_add(void**slot,uint64_t id,
	uint32_t owner_uid){
	struct fuse_object*object=NULL;
	int r=0;
	if(!slot)return;
	if((r=fuse_root_prepare()))goto fail;
	if(!(object=zalloc(sizeof(*object)))){r=ENOMEM;goto fail;}
	object->id=id;
	object->owner_uid=owner_uid;
	object->generation=1;
	spinlock_init(&object->lock);
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("fuse-ipcbus-refs");
	object->refs=1;
	if(snprintf(object->path,sizeof(object->path),FUSE_BUS_PATH"/%llu",
	   (unsigned long long)object->id)>=(int)sizeof(object->path)){
		r=ENAMETOOLONG;
		goto fail;
	}
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0400,NULL,fuse_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"State",
		IPCBUS_PROP_READONLY,0400,NULL,fuse_state_read,object,
		&object->state);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Limits",
		IPCBUS_PROP_REVIEW,0600,fuse_limits_review,fuse_limits_read,
		object,&object->limits);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Capabilities",
		IPCBUS_PROP_READONLY,0444,NULL,fuse_capabilities_read,object,
		&object->capabilities);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",0400,
		&object->changed);
	if(!r)r=ipcbus_kmethod_create_group(object->path,"Abort",0,0,0700,fuse_abort_call,object,&object->abort);
	if(r)goto fail;
	if(object->owner_uid){
		ipcbus_kproperty_set_perm(object->info,object->owner_uid,0,0400,NULL,0);
		ipcbus_kproperty_set_perm(object->state,object->owner_uid,0,0400,NULL,0);
		ipcbus_kproperty_set_perm(object->limits,object->owner_uid,0,0600,NULL,0);
		ipcbus_kchannel_set_perm(object->changed,object->owner_uid,0,0400,NULL,0);
		ipcbus_kmethod_set_perm(object->abort, object->owner_uid, 0,
					0700, NULL, 0);
	}
	if((r=ipcbus_collection_add(&fuse_root,object->path,
	   (uint32_t)MIN(object->id,(uint64_t)UINT32_MAX))))goto fail;
	__atomic_store_n(slot,object,__ATOMIC_RELEASE);
	return;
fail:
	if(object){
		if(object->path[0])
			ipcbus_collection_remove(&fuse_root,object->path);
		ipcbus_kmethod_destroy(object->abort);
		ipcbus_kchannel_destroy(object->changed);
		ipcbus_kproperty_destroy(object->capabilities);
		ipcbus_kproperty_destroy(object->limits);
		ipcbus_kproperty_destroy(object->state);
		ipcbus_kproperty_destroy(object->info);
		free(object);
	}
	if(r)log_warn("fuse ipcbus: cannot publish connection: %s",strerror(r));
}

void fuse_ipcbus_connection_remove(void**slot){
	struct fuse_object*object;
	uintn_t flags;
	if(!slot)return;
	flags=spinlock_lock_irqsave(&fuse_publish_lock);
	object=__atomic_exchange_n(slot,NULL,__ATOMIC_ACQ_REL);
	if(!object){spinlock_unlock_irqrestore(&fuse_publish_lock,flags);return;}
	spinlock_lock(&object->ref_lock);
	object->removed=true;
	spinlock_unlock(&object->ref_lock);
	spinlock_unlock_irqrestore(&fuse_publish_lock,flags);
	ipcbus_collection_remove(&fuse_root,object->path);
	fuse_object_wait(object);
	ipcbus_kmethod_destroy(object->abort);object->abort=NULL;
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kproperty_destroy(object->capabilities);
	object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->limits);object->limits=NULL;
	ipcbus_kproperty_destroy(object->state);object->state=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
	fuse_object_put(object);
}

void fuse_ipcbus_connection_notify(void**slot){
	struct fuse_object*object=fuse_object_get(slot);
	fuse_connection_info info;
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t sequence;
	if(!object)return;
	fuse_object_info(object,&info);
	sequence=__atomic_add_fetch(&object->sequence,1,__ATOMIC_ACQ_REL);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,MIN(sequence,(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"monotonic_ns");
	ipcbus_write_int(&w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"connected");ipcbus_write_bool(&w,info.connected);
	ipcbus_write_key(&w,"aborted");ipcbus_write_bool(&w,info.aborted);
	ipcbus_write_key(&w,"waiting");ipcbus_write_int(&w,info.pending);
	ipcbus_write_key(&w,"max_background");
	ipcbus_write_int(&w,info.max_background);
	ipcbus_write_key(&w,"congestion_threshold");
	ipcbus_write_int(&w,info.congestion_threshold);
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&object->changed)
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
	fuse_object_put(object);
}

REGISTER_IPCBUS_NAMESPACE(fuse,FUSE_BUS_PATH,fuse_root_prepare);

// SPDX-License-Identifier: GPL-2.0-only
/* Remote-filesystem memory regions and firmware-service sessions. */

#define TAG "rmtfs-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/mm/memory.h>
#include<platform.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include"rmtfs-mem.h"

#define RMTFS_BUS_PATH "/kernel/soc/rmtfs"
#define RMTFS_SESSION_NAME "session"
#define RMTFS_PATH_MAX 256U

struct rmtfs_session{
	struct rmtfs_object*object;
	struct rmtfs_session*next;
	ipcbus_kwatch*watch;
	ipcbus_kchannel*events;
	ipcbus_kproperty*owner_bus_prop;
	ipcbus_kproperty*state;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*read;
	ipcbus_kmethod*write;
	ipcbus_kmethod*map;
	ipcbus_kmethod*close;
	work_struct destroy_work;
	char path[RMTFS_PATH_MAX];
	uint64_t instance;
	uint64_t owner_bus;
	uint64_t sequence;
	bool closed;
	bool stopping;
	bool destroy_queued;
};

struct rmtfs_object{
	qcom_rmtfs_mem*mem;
	struct rmtfs_session*session;
	spinlock lock;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t instance;
	char path[192];
	ipcbus_kproperty*device_prop;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*state;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*open;
	bool removed;
};

static spinlock rmtfs_pointer_lock=spinlock_initiator;
static mutex rmtfs_root_lock=mutex_initiator("rmtfs-ipcbus-root");
static workqueue*rmtfs_destroy_wq;
static ipcbus_collection rmtfs_root;
static uint64_t next_instance,next_session;
static bool rmtfs_root_ready;

static void rmtfs_session_queue_destroy(struct rmtfs_session*session);

static int rmtfs_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&rmtfs_root_lock);
	if(!rmtfs_root_ready){
		if(!(r=ipcbus_collection_init(&rmtfs_root,RMTFS_BUS_PATH)))
			rmtfs_root_ready=true;
	}
	mutex_unlock(&rmtfs_root_lock);
	return r;
}

static void rmtfs_object_get(struct rmtfs_object*object){
	spinlock_lock(&object->ref_lock);
	object->refs++;
	spinlock_unlock(&object->ref_lock);
}

static void rmtfs_object_put(struct rmtfs_object*object){
	bool wake=false,free_object=false;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->ref_lock);
	if(wake)wait_queue_wake_all(&object->refs_wait);
	if(free_object)free(object);
}

static void rmtfs_object_wait_sessions(struct rmtfs_object*object){
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,
			&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
}

static int rmtfs_property_string_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	return ipcbus_write_string(w,priv);
}

static bool rmtfs_assigned(qcom_rmtfs_mem*mem){
	uintn_t flags=spinlock_lock_irqsave(&mem->lock);
	bool assigned=mem->assignment_active;
	spinlock_unlock_irqrestore(&mem->lock,flags);
	return assigned;
}

static bool rmtfs_ready(qcom_rmtfs_mem*mem){
	uintn_t flags=spinlock_lock_irqsave(&mem->lock);
	bool ready=mem->ready&&!mem->removing&&mem->base;
	spinlock_unlock_irqrestore(&mem->lock,flags);
	return ready;
}

static int rmtfs_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct rmtfs_object*object=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"size_bytes");
	ipcbus_write_int(w,MIN(object->mem->size,(size_t)INT64_MAX));
	ipcbus_write_key(w,"client_id");ipcbus_write_int(w,object->mem->client_id);
	ipcbus_write_key(w,"secure");ipcbus_write_bool(w,
		rmtfs_assigned(object->mem));
	ipcbus_write_map_end(w);
	return w->error;
}

static int rmtfs_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct rmtfs_object*object=priv;
	bool assigned=rmtfs_assigned(object->mem);
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"assigned");ipcbus_write_bool(w,assigned);
	ipcbus_write_key(w,"peer_online");ipcbus_write_bool(w,assigned);
	ipcbus_write_map_end(w);
	return w->error;
}

static int rmtfs_capabilities_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"read");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"write");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"map");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"revocable_mapping");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"max_payload_bytes");ipcbus_write_int(w,65536);
	ipcbus_write_map_end(w);
	return w->error;
}

static int rmtfs_object_instance_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct rmtfs_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,MIN(object->instance,(uint64_t)INT64_MAX));
}

static int rmtfs_session_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct rmtfs_session*session=priv;
	uint64_t sequence=__atomic_load_n(&session->sequence,__ATOMIC_ACQUIRE);
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"active");
	ipcbus_write_bool(w,!session->closed&&!session->stopping);
	ipcbus_write_key(w,"assigned");
	ipcbus_write_bool(w,rmtfs_assigned(session->object->mem));
	ipcbus_write_key(w,"sequence");
	ipcbus_write_int(w,MIN(sequence,(uint64_t)INT64_MAX));
	ipcbus_write_map_end(w);
	return w->error;
}

static int rmtfs_session_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"map");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"event_payload");
	ipcbus_write_string(w,"connection-state-only");
	ipcbus_write_map_end(w);
	return w->error;
}

static int rmtfs_access_check(struct rmtfs_session*session){
	qcom_rmtfs_mem*mem=session->object->mem;
	uintn_t flags;
	int r=0;
	flags=spinlock_lock_irqsave(&mem->lock);
	if(!mem->ready||mem->removing||!mem->base)r=ENODEV;
	else if(mem->assignment_active)r=EACCES;
	spinlock_unlock_irqrestore(&mem->lock,flags);
	return r;
}

static int rmtfs_parse_range(ipcbus_view request,qcom_rmtfs_mem*mem,
	uint64_t*offset,uint64_t*length){
	int64_t start,count;
	size_t i;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	for(i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"offset_bytes")&&strcmp(key,"length")))
			return EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(request,"offset_bytes"),&start)||
	   !ipcbus_view_int(ipcbus_view_get(request,"length"),&count))
		return EINVAL;
	if(start<0||count<0)return ERANGE;
	*offset=(uint64_t)start;
	*length=(uint64_t)count;
	if(*offset>mem->size||*length>mem->size-*offset)return ERANGE;
	return 0;
}

static int rmtfs_session_read_call(ipcbus_kcall*call,void*priv){
	struct rmtfs_session*session=priv;
	qcom_rmtfs_mem*mem=session->object->mem;
	uint64_t offset,length;
	ipcbus_writer w;
	const void*data;
	size_t value_len;
	int r;
	if(ipcbus_kcall_bus(call)!=session->owner_bus)return -EACCES;
	if((r=rmtfs_parse_range(ipcbus_kcall_request(call),mem,&offset,&length)))
		return -r;
	if((r=rmtfs_access_check(session)))return -r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_blob(&w,(const uint8_t*)mem->base+offset,(size_t)length);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&value_len);
	if(!r)r=ipcbus_kcall_reply(call,data,value_len);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int rmtfs_session_write_call(ipcbus_kcall*call,void*priv){
	struct rmtfs_session*session=priv;
	qcom_rmtfs_mem*mem=session->object->mem;
	ipcbus_view request=ipcbus_kcall_request(call);
	const void*blob=ipcbus_view_blob(ipcbus_view_get(request,"data"),NULL);
	size_t blob_len=0,before,after,value_len,i;
	uint64_t offset;
	int64_t start;
	ipcbus_writer w;
	const void*data;
	int r;
	if(ipcbus_kcall_bus(call)!=session->owner_bus)return -EACCES;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"offset_bytes")&&strcmp(key,"data")))
			return -EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(request,"offset_bytes"),&start)||
	   start<0)return -EINVAL;
	blob=ipcbus_view_blob(ipcbus_view_get(request,"data"),&blob_len);
	if(!blob&&blob_len)return -EINVAL;
	offset=(uint64_t)start;
	if(offset>mem->size||blob_len>mem->size-offset)return -ERANGE;
	if((r=rmtfs_access_check(session)))return -r;
	if(!rmtfs_ready(mem))return -ENODEV;
	before=__atomic_load_n(&mem->users,__ATOMIC_ACQUIRE);
	memcpy((uint8_t*)mem->base+offset,blob,blob_len);
	mem_barrier();
	after=__atomic_load_n(&mem->users,__ATOMIC_ACQUIRE);
	(void)before;(void)after;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"completed");
	ipcbus_write_int(&w,MIN(blob_len,(size_t)INT64_MAX));
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&value_len);
	if(!r)r=ipcbus_kcall_reply(call,data,value_len);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int rmtfs_session_map_call(ipcbus_kcall*call,void*priv){
	struct rmtfs_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t offset,length;
	bool writable;
	size_t i;
	if(ipcbus_kcall_bus(call)!=session->owner_bus)return -EACCES;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"offset_bytes")&&strcmp(key,"length")&&
		   strcmp(key,"writable")))return -EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(request,"offset_bytes"),&offset)||
	   !ipcbus_view_int(ipcbus_view_get(request,"length"),&length)||
	   !ipcbus_view_bool(ipcbus_view_get(request,"writable"),&writable))
		return -EINVAL;
	if(offset<0||length<0)return -ERANGE;
	if((uint64_t)offset>session->object->mem->size||
	   (uint64_t)length>session->object->mem->size-(uint64_t)offset)
		return -ERANGE;
	return -EOPNOTSUPP;
}

static int rmtfs_session_close_call(ipcbus_kcall*call,void*priv){
	struct rmtfs_session*session=priv;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	if(ipcbus_kcall_bus(call)!=session->owner_bus)return -EACCES;
	spinlock_lock(&session->object->lock);
	session->closed=true;
	spinlock_unlock(&session->object->lock);
	rmtfs_session_queue_destroy(session);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static void rmtfs_session_gone(uint64_t bus,void*priv){
	struct rmtfs_session*session=priv;
	(void)bus;
	spinlock_lock(&session->object->lock);
	session->closed=true;
	spinlock_unlock(&session->object->lock);
	rmtfs_session_queue_destroy(session);
}

static void rmtfs_session_send(struct rmtfs_session*session,const char*kind){
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t sequence=++session->sequence;
	uint64_t now=system_sample_ns();
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,MIN(sequence,(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"monotonic_ns");
	ipcbus_write_int(&w,MIN(now,(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"kind");ipcbus_write_string(&w,kind);
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&session->events)
		(void)ipcbus_kchannel_send(session->events,data,length);
	ipcbus_writer_fini(&w);
}

static void rmtfs_session_free(struct rmtfs_session*session){
	struct rmtfs_object*object;
	struct rmtfs_session**link;
	if(!session)return;
	object=session->object;
	ipcbus_kwatch_cancel(session->watch);session->watch=NULL;
	rmtfs_session_send(session,"peer-offline");
	spinlock_lock(&object->lock);
	for(link=&object->session;*link&&*link!=session;link=&(*link)->next);
	if(*link==session)*link=session->next;
	spinlock_unlock(&object->lock);
	ipcbus_kmethod_destroy(session->close);session->close=NULL;
	ipcbus_kmethod_destroy(session->map);session->map=NULL;
	ipcbus_kmethod_destroy(session->write);session->write=NULL;
	ipcbus_kmethod_destroy(session->read);session->read=NULL;
	ipcbus_kproperty_destroy(session->capabilities);
	session->capabilities=NULL;
	ipcbus_kproperty_destroy(session->state);session->state=NULL;
	ipcbus_kproperty_destroy(session->owner_bus_prop);
	session->owner_bus_prop=NULL;
	ipcbus_kchannel_destroy(session->events);session->events=NULL;
	rmtfs_object_put(object);
	free(session);
}

static void rmtfs_session_destroy_work(work_struct*work){
	struct rmtfs_session*session=container_of_work(work,struct rmtfs_session,
		destroy_work);
	rmtfs_session_free(session);
}

static void rmtfs_session_queue_destroy(struct rmtfs_session*session){
	if(!session||__atomic_exchange_n(&session->destroy_queued,true,
	   __ATOMIC_ACQ_REL))return;
	__atomic_store_n(&session->stopping,true,__ATOMIC_RELEASE);
	(void)queue_work(rmtfs_destroy_wq?rmtfs_destroy_wq:system_wq,
		&session->destroy_work);
}

static int rmtfs_session_methods_create(struct rmtfs_session*session){
	int r;
	if((r=ipcbus_kmethod_create_mode(session->path,"Read",0,0600,
	   rmtfs_session_read_call,session,&session->read)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"Write",0,0600,
	   rmtfs_session_write_call,session,&session->write)))return r;
	if((r=ipcbus_kmethod_create_mode(session->path,"Map",0,0600,
	   rmtfs_session_map_call,session,&session->map)))return r;
	return ipcbus_kmethod_create_mode(session->path,"Close",0,0600,
		rmtfs_session_close_call,session,&session->close);
}

static void rmtfs_session_destroy(struct rmtfs_session*session){
	if(session)rmtfs_session_free(session);
}

static int rmtfs_session_create(struct rmtfs_object*object,
	ipcbus_kcall*call,bool writable){
	struct rmtfs_session*session=NULL;
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t instance,bus=ipcbus_kcall_bus(call);
	int r;
	(void)writable;
	if(!(session=zalloc(sizeof(*session))))return -ENOMEM;
	INIT_WORK(&session->destroy_work,rmtfs_session_destroy_work);
	session->owner_bus=bus;
	session->object=object;
	rmtfs_object_get(object);
	do{
		instance=__atomic_add_fetch(&next_session,1,__ATOMIC_ACQ_REL);
	}while(!instance);
	session->instance=instance;
	if(snprintf(session->path,sizeof(session->path),"%s/"RMTFS_SESSION_NAME
	   "/%llx",object->path,(unsigned long long)instance)>=
	   (int)sizeof(session->path)){
		r=ENAMETOOLONG;
		goto fail;
	}
	if((r=ipcbus_kchannel_create_mode(session->path,"Events",0400,
	   &session->events)))goto fail;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,bus);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kproperty_create_mode(session->path,"OwnerBus",
		IPCBUS_PROP_READONLY,0400,data,length,NULL,NULL,
		&session->owner_bus_prop);
	ipcbus_writer_fini(&w);
	if(r)goto fail;
	if((r=ipcbus_kproperty_create_lazy(session->path,"State",
	   IPCBUS_PROP_READONLY,0400,NULL,rmtfs_session_state_read,session,
	   &session->state)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(session->path,"Capabilities",
	   IPCBUS_PROP_READONLY,0400,NULL,rmtfs_session_capabilities_read,
	   session,&session->capabilities)))goto fail;
	if((r=rmtfs_session_methods_create(session)))goto fail;
	ipcbus_kproperty_set_owner_bus(session->owner_bus_prop,bus);
	ipcbus_kproperty_set_owner_bus(session->state,bus);
	ipcbus_kproperty_set_owner_bus(session->capabilities,bus);
	ipcbus_kchannel_set_owner_bus(session->events,bus);
	ipcbus_kmethod_set_owner_bus(session->read,bus);
	ipcbus_kmethod_set_owner_bus(session->write,bus);
	ipcbus_kmethod_set_owner_bus(session->map,bus);
	ipcbus_kmethod_set_owner_bus(session->close,bus);
	spinlock_lock(&object->lock);
	if(object->removed||object->session){
		spinlock_unlock(&object->lock);
		r=object->removed?ENODEV:EBUSY;
		goto fail;
	}
	object->session=session;
	spinlock_unlock(&object->lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,session->path);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,session->instance);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	if(!r)r=ipcbus_kcall_watch_bus(call,rmtfs_session_gone,session,
		&session->watch);
	ipcbus_writer_fini(&w);
	if(r==EINVAL)r=0;
	if(r){
		spinlock_lock(&object->lock);
		session->closed=true;
		spinlock_unlock(&object->lock);
		rmtfs_session_queue_destroy(session);
		return -r;
	}
	rmtfs_session_send(session,"assignment");
	return 0;
fail:
	rmtfs_session_destroy(session);
	return -r;
}

static int rmtfs_open_call(ipcbus_kcall*call,void*priv){
	struct rmtfs_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	bool writable=false;
	size_t i;
	if(ipcbus_kcall_bus(call)==0)return -EACCES;
	if(request.at){
		if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
		for(i=0;i<ipcbus_view_count(request);i++){
			const char*key=ipcbus_view_key_at(request,i,NULL);
			if(!key||strcmp(key,"writable"))return -EINVAL;
		}
		if(ipcbus_view_get(request,"writable").at&&
		   !ipcbus_view_bool(ipcbus_view_get(request,"writable"),
		   &writable))return -EINVAL;
	}
	spinlock_lock(&object->lock);
	if(object->removed){
		spinlock_unlock(&object->lock);
		return -ENODEV;
	}
	spinlock_unlock(&object->lock);
	return rmtfs_session_create(object,call,writable);
}

static void rmtfs_object_members_destroy(struct rmtfs_object*object){
	ipcbus_kmethod_destroy(object->open);object->open=NULL;
	ipcbus_kproperty_destroy(object->capabilities);
	object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->state);object->state=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
	ipcbus_kproperty_destroy(object->instance_prop);object->instance_prop=NULL;
	ipcbus_kproperty_destroy(object->device_prop);object->device_prop=NULL;
}

static int rmtfs_object_create(qcom_rmtfs_mem*mem){
	struct rmtfs_object*object;
	uint64_t instance;
	int r=0;
	if(!(object=zalloc(sizeof(*object))))return ENOMEM;
	spinlock_init(&object->lock);
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("rmtfs-ipcbus-refs");
	object->refs=1;
	object->mem=mem;
	do{instance=__atomic_add_fetch(&next_instance,1,__ATOMIC_ACQ_REL);}
	while(!instance);
	object->instance=instance;
	if((r=kobject_bus_path(object->path,sizeof(object->path),RMTFS_BUS_PATH,
	   mem->dev->id)))goto fail;
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Device",
		IPCBUS_PROP_READONLY,0400,NULL,rmtfs_property_string_read,
		object->path,&object->device_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Instance",
		IPCBUS_PROP_READONLY,0400,NULL,rmtfs_object_instance_read,object,
		&object->instance_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0400,NULL,rmtfs_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"State",
		IPCBUS_PROP_READONLY,0400,NULL,rmtfs_state_read,object,
		&object->state);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Capabilities",
		IPCBUS_PROP_READONLY,0400,NULL,rmtfs_capabilities_read,object,
		&object->capabilities);
	if(!r)r=ipcbus_kmethod_create_mode(object->path,"Open",0,0600,
		rmtfs_open_call,object,&object->open);
	if(r)goto fail;
	if((r=ipcbus_collection_add(&rmtfs_root,object->path,
	   (uint32_t)instance)))goto fail;
	spinlock_lock(&rmtfs_pointer_lock);
	if(mem->ipcbus)r=EEXIST;
	else mem->ipcbus=object;
	spinlock_unlock(&rmtfs_pointer_lock);
	if(r){
		ipcbus_collection_remove(&rmtfs_root,object->path);
		goto fail;
	}
	return 0;
fail:
	rmtfs_object_members_destroy(object);
	free(object);
	return r;
}

int rmtfs_ipcbus_register(qcom_rmtfs_mem*mem){
	int r;
	if(!mem||!mem->dev||!mem->dev->id[0])return EINVAL;
	if((r=rmtfs_root_prepare()))return r;
	return rmtfs_object_create(mem);
}

void rmtfs_ipcbus_unregister(qcom_rmtfs_mem*mem){
	struct rmtfs_object*object;
	struct rmtfs_session*session;
	if(!mem)return;
	spinlock_lock(&rmtfs_pointer_lock);
	object=mem->ipcbus;
	mem->ipcbus=NULL;
	spinlock_unlock(&rmtfs_pointer_lock);
	if(!object)return;
	spinlock_lock(&object->lock);
	object->removed=true;
	spinlock_unlock(&object->lock);
	ipcbus_collection_remove(&rmtfs_root,object->path);
	rmtfs_object_members_destroy(object);
	spinlock_lock(&object->lock);
	for(session=object->session;session;session=session->next){
		session->closed=true;
		session->stopping=true;
		rmtfs_session_queue_destroy(session);
	}
	spinlock_unlock(&object->lock);
	rmtfs_object_wait_sessions(object);
	rmtfs_object_put(object);
}

static void rmtfs_ipcbus_init(void){
	rmtfs_destroy_wq=alloc_ordered_workqueue("rmtfs-ipcbus-destroy",0);
	if(!rmtfs_destroy_wq)log_error("RMTFS ipcbus work queue unavailable");
}

REGISTER_IPCBUS_NAMESPACE(rmtfs,RMTFS_BUS_PATH,rmtfs_root_prepare);
REGISTER_TASK_INIT(rmtfs_ipcbus_init);

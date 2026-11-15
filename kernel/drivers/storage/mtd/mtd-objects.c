/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mtd-objects"
#include<kernel/ns/capable.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/ipcbus-snapshot.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/storage/mtd.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include"core/mtd-core.h"
#include"core/mtd-objects.h"

#define MTD_OBJECT_PATH "/kernel/mtd"
#define MTD_SESSION_NAME "session"
#define MTD_IO_MAX (16U*1024U*1024U)
#define MTD_NAME_MAX 128

struct mtd_object;
struct mtd_session;

struct mtd_session{
	char path[256];
	uint64_t instance;
	uint64_t owner_bus;
	unsigned refs;
	bool closed;
	bool destroying;
	bool read_only;
	struct mtd_object*object;
	mtd_info*mtd;
	struct mtd_session*next;
	work_struct destroy_work;
	ipcbus_kwatch*watch;
	ipcbus_kproperty*device_prop;
	ipcbus_kproperty*mode_prop;
	ipcbus_kproperty*read_only_prop;
	ipcbus_kproperty*capabilities_prop;
	ipcbus_kmethod*read;
	ipcbus_kmethod*write;
	ipcbus_kmethod*erase;
	ipcbus_kmethod*lock;
	ipcbus_kmethod*bad_block;
	ipcbus_kmethod*mark_bad;
	ipcbus_kmethod*sync;
	ipcbus_kmethod*close;
};

struct mtd_object{
	char name[MTD_NAME_MAX];
	char path[256];
	uint64_t instance;
	uint64_t generation;
	bool partition;
	bool removed;
	mtd_info*mtd;
	struct mtd_object*parent;
	struct mtd_object*next;
	struct mtd_session*sessions;
	ipcbus_kproperty*info;
	ipcbus_kproperty*regions;
	ipcbus_kproperty*ecc;
	ipcbus_kproperty*partitions;
	ipcbus_kproperty*generation_prop;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*open;
	ipcbus_kmethod*snapshot;
	ipcbus_kmethod*add_partition;
	ipcbus_kmethod*remove_partition;
	ipcbus_kchannel*changed;
};

static mutex mtd_objects_lock=mutex_initiator("mtd-objects");
static struct mtd_object*mtd_objects;
static ipcbus_collection mtd_root;
static ipcbus_kproperty*mtd_root_capabilities;
static bool mtd_objects_ready;
static uint64_t mtd_object_serial;
static uint64_t mtd_session_serial;

static const char*const mtd_object_properties[]={
	"Info","Regions","Ecc","Partitions","Generation","Capabilities",
};
static const char*const mtd_object_methods[]={
	"Open","Snapshot","AddPartition","RemovePartition",
};
static const char*const mtd_object_channels[]={"Changed"};
static const char*const mtd_session_properties[]={
	"Device","Mode","ReadOnly","Capabilities",
};
static const char*const mtd_session_methods[]={
	"Read","Write","Erase","Lock","BadBlock","MarkBad","Sync","Close",
};

static struct mtd_object*mtd_object_find_mtd_locked(mtd_info*mtd){
	if(!mtd)return NULL;
	for(struct mtd_object*o=mtd_objects;o;o=o->next)
		if(!o->removed&&o->mtd==mtd)return o;
	return NULL;
}

static struct mtd_object*mtd_object_find_path_locked(const char*path){
	if(!path)return NULL;
	for(struct mtd_object*o=mtd_objects;o;o=o->next)
		if(!o->removed&&!strcmp(o->path,path))return o;
	return NULL;
}

static int mtd_object_count_locked(struct mtd_object*parent){
	int count=0;
	for(struct mtd_object*o=mtd_objects;o;o=o->next)
		if(!o->removed&&o->partition&&o->parent==parent)count++;
	return count;
}

static int mtd_arg_int(ipcbus_view view,const char*name,int64_t min,
	int64_t max,int64_t*out){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(view,name),&value))return EINVAL;
	if(value<min||value>max)return ERANGE;
	*out=value;
	return 0;
}

static int mtd_arg_bool(ipcbus_view view,const char*name,bool*out,
	bool*present){
	ipcbus_view value=ipcbus_view_get(view,name);
	if(!value.at){
		if(present)*present=false;
		return 0;
	}
	if(!ipcbus_view_bool(value,out))return EINVAL;
	if(present)*present=true;
	return 0;
}

static int mtd_check_keys(ipcbus_view view,const char*const*keys,
	size_t nkeys){
	for(size_t i=0;i<ipcbus_view_count(view);i++){
		const char*key=ipcbus_view_key_at(view,i,NULL);
		bool found=false;
		if(!key)return EINVAL;
		for(size_t k=0;k<nkeys;k++)if(!strcmp(key,keys[k])){
			found=true;
			break;
		}
		if(!found)return EINVAL;
	}
	return 0;
}

static int mtd_check_empty_request(ipcbus_kcall*call){
	ipcbus_view request=ipcbus_kcall_request(call);
	if(!request.at||ipcbus_view_is_null(request))return 0;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	return ipcbus_view_count(request)?EINVAL:0;
}

static int mtd_write_capabilities(ipcbus_writer*w,
	const char*const*properties,size_t nproperties,
	const char*const*methods,size_t nmethods,
	const char*const*channels,size_t nchannels){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nproperties;i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nmethods;i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nchannels;i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,MTD_IO_MAX);
	ipcbus_write_map_end(w);
	return w->error;
}

static const char*mtd_type_name(uint8_t type){
	switch(type){
		case MTD_RAM:return "ram";
		case MTD_ROM:return "rom";
		case MTD_NORFLASH:return "nor";
		case MTD_NANDFLASH:return "nand";
		case MTD_ABSENT:return "absent";
		default:return "unknown";
	}
}

static void mtd_event(struct mtd_object*object,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!object||!object->changed||!name)return;
	ipcbus_writer_init(&w,NULL,0);
	if(!ipcbus_write_string(&w,name)&&!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kchannel_send(object->changed,data,len);
	ipcbus_writer_fini(&w);
}

static int mtd_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct mtd_object*object=priv;
	uint8_t flags[8];
	mtd_info*mtd;
	(void)read;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	mtd=object->removed?NULL:object->mtd;
	if(mtd&&mtd_get_live(mtd))mtd=NULL;
	mutex_unlock(&mtd_objects_lock);
	if(!mtd)return ENODEV;
	for(unsigned i=0;i<sizeof(flags);i++)flags[i]=(uint8_t)(mtd->flags>>(i*8));
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,mtd->name);
	ipcbus_write_key(w,"type");ipcbus_write_string(w,mtd_type_name(mtd->type));
	ipcbus_write_key(w,"size_bytes");ipcbus_write_int(w,(int64_t)mtd->size);
	ipcbus_write_key(w,"erase_bytes");ipcbus_write_int(w,mtd->erasesize);
	ipcbus_write_key(w,"write_bytes");ipcbus_write_int(w,mtd->writesize);
	ipcbus_write_key(w,"oob_bytes");ipcbus_write_int(w,mtd->oobsize);
	ipcbus_write_key(w,"writable");
	ipcbus_write_bool(w,!!(mtd->flags&MTD_WRITEABLE));
	ipcbus_write_key(w,"flags");ipcbus_write_blob(w,flags,sizeof(flags));
	ipcbus_write_map_end(w);
	mtd_put_live(mtd);
	return w->error;
}

static int mtd_regions_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,1);
	ipcbus_write_map_end(w);
	return w->error;
}

static int mtd_ecc_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct mtd_object*object=priv;
	mtd_info*mtd;
	(void)read;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	mtd=object->removed?NULL:object->mtd;
	if(mtd&&mtd_get_live(mtd))mtd=NULL;
	mutex_unlock(&mtd_objects_lock);
	if(!mtd)return ENODEV;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"corrected");ipcbus_write_int(w,mtd->ecc_corrected);
	ipcbus_write_key(w,"failed");ipcbus_write_int(w,mtd->ecc_failed);
	ipcbus_write_key(w,"bad_blocks");ipcbus_write_int(w,mtd->badblocks);
	ipcbus_write_key(w,"bad_block_table_blocks");
	ipcbus_write_int(w,mtd->bbtblocks);
	ipcbus_write_map_end(w);
	mtd_put_live(mtd);
	return w->error;
}

static int mtd_partitions_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct mtd_object*object=priv;
	int count;
	(void)read;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	count=object->removed?0:mtd_object_count_locked(object);
	mutex_unlock(&mtd_objects_lock);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,count);
	ipcbus_write_map_end(w);
	return w->error;
}

static int mtd_generation_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct mtd_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,__atomic_load_n(&object->generation,
		__ATOMIC_ACQUIRE));
}

static int mtd_object_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	return mtd_write_capabilities(w,mtd_object_properties,
		ARRAY_SIZE(mtd_object_properties),mtd_object_methods,
		ARRAY_SIZE(mtd_object_methods),mtd_object_channels,
		ARRAY_SIZE(mtd_object_channels));
}

static int mtd_regions_snapshot(ipcbus_kcall*call,struct mtd_object*object){
	ipcbus_writer w;
	mtd_info*mtd;
	const void*data;
	size_t len;
	int r;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	mtd=object->removed?NULL:object->mtd;
	if(mtd&&mtd_get_live(mtd))mtd=NULL;
	mutex_unlock(&mtd_objects_lock);
	if(!mtd)return -ENODEV;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"erase_bytes");
	ipcbus_write_int(&w,mtd->erasesize);
	ipcbus_write_key(&w,"blocks");
	ipcbus_write_int(&w,mtd->erasesize?
		(int64_t)(mtd->size/mtd->erasesize):0);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	mtd_put_live(mtd);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_snapshot_reply(call,data,len,1,
		__atomic_load_n(&object->instance,__ATOMIC_ACQUIRE),
		__atomic_load_n(&object->generation,__ATOMIC_ACQUIRE),
		"ipcbus-value");
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int mtd_partitions_snapshot(ipcbus_kcall*call,struct mtd_object*object){
	struct mtd_object*part;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(part=mtd_objects;part;part=part->next){
		mtd_info*mtd;
		if(part->removed||!part->partition||part->parent!=object)continue;
		mtd=part->mtd;
		if(mtd&&!mtd_get_live(mtd)){
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"device");ipcbus_write_string(&w,part->path);
			ipcbus_write_key(&w,"offset_bytes");
			ipcbus_write_int(&w,(int64_t)mtd->offset);
			ipcbus_write_key(&w,"size_bytes");
			ipcbus_write_int(&w,(int64_t)mtd->size);
			ipcbus_write_key(&w,"read_only");
			ipcbus_write_bool(&w,!(mtd->flags&MTD_WRITEABLE));
			ipcbus_write_map_end(&w);
			mtd_put_live(mtd);
		}
	}
	ipcbus_write_array_end(&w);
	mutex_unlock(&mtd_objects_lock);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_snapshot_reply(call,data,len,1,
		__atomic_load_n(&object->instance,__ATOMIC_ACQUIRE),
		__atomic_load_n(&object->generation,__ATOMIC_ACQUIRE),
		"ipcbus-value");
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int mtd_snapshot_call(ipcbus_kcall*call,void*priv){
	struct mtd_object*object=priv;
	uint64_t generation;
	const char*property;
	int r;
	if((r=ipcbus_snapshot_request(call,&property,&generation)))return -r;
	(void)generation;
	if(!strcmp(property,"Regions"))return mtd_regions_snapshot(call,object);
	if(!strcmp(property,"Partitions"))
		return mtd_partitions_snapshot(call,object);
	return -EINVAL;
}

static void mtd_session_destroy_work(work_struct*work);
static void mtd_session_queue_destroy(struct mtd_session*session);

static void mtd_session_unlink_locked(struct mtd_session*session){
	struct mtd_session**link=&session->object->sessions;
	while(*link&&*link!=session)link=&(*link)->next;
	if(*link)*link=session->next;
	session->next=NULL;
}

static void mtd_session_close_locked(struct mtd_session*session){
	if(session->closed)return;
	session->closed=true;
	mtd_session_unlink_locked(session);
	if(!session->refs)mtd_session_queue_destroy(session);
}

static int mtd_session_enter(struct mtd_session*session){
	int r=0;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	if(session->closed)r=ESTALE;
	else if(session->object->removed)r=ENODEV;
	else session->refs++;
	mutex_unlock(&mtd_objects_lock);
	return r;
}

static void mtd_session_leave(struct mtd_session*session){
	bool drop;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	if(session->refs)session->refs--;
	drop=session->closed&&!session->refs;
	if(drop)mtd_session_queue_destroy(session);
	mutex_unlock(&mtd_objects_lock);
}

static void mtd_session_gone(uint64_t bus,void*priv){
	struct mtd_session*session=priv;
	(void)bus;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	mtd_session_close_locked(session);
	mutex_unlock(&mtd_objects_lock);
}

static void mtd_session_destroy(struct mtd_session*session){
	ipcbus_kwatch_cancel(session->watch);session->watch=NULL;
	ipcbus_kmethod_destroy(session->close);session->close=NULL;
	ipcbus_kmethod_destroy(session->sync);session->sync=NULL;
	ipcbus_kmethod_destroy(session->mark_bad);session->mark_bad=NULL;
	ipcbus_kmethod_destroy(session->bad_block);session->bad_block=NULL;
	ipcbus_kmethod_destroy(session->lock);session->lock=NULL;
	ipcbus_kmethod_destroy(session->erase);session->erase=NULL;
	ipcbus_kmethod_destroy(session->write);session->write=NULL;
	ipcbus_kmethod_destroy(session->read);session->read=NULL;
	ipcbus_kproperty_destroy(session->capabilities_prop);
	session->capabilities_prop=NULL;
	ipcbus_kproperty_destroy(session->read_only_prop);
	session->read_only_prop=NULL;
	ipcbus_kproperty_destroy(session->mode_prop);session->mode_prop=NULL;
	ipcbus_kproperty_destroy(session->device_prop);session->device_prop=NULL;
	if(session->mtd)mtd_put_live(session->mtd);
	free(session);
}

static void mtd_session_destroy_work(work_struct*work){
	mtd_session_destroy(container_of_work(work,struct mtd_session,
		destroy_work));
}

static void mtd_session_queue_destroy(struct mtd_session*session){
	if(!session||__atomic_exchange_n(&session->destroying,true,
	   __ATOMIC_ACQ_REL))return;
	INIT_WORK(&session->destroy_work,mtd_session_destroy_work);
	if(!queue_work(system_wq,&session->destroy_work))
		log_error("cannot queue MTD session destruction");
}

static int mtd_session_device_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct mtd_session*session=priv;
	(void)read;
	return ipcbus_write_string(w,session->object->path);
}

static int mtd_session_mode_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	return ipcbus_write_string(w,"normal");
}

static int mtd_session_read_only_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct mtd_session*session=priv;
	(void)read;
	return ipcbus_write_bool(w,session->read_only);
}

static int mtd_session_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	return mtd_write_capabilities(w,mtd_session_properties,
		ARRAY_SIZE(mtd_session_properties),mtd_session_methods,
		ARRAY_SIZE(mtd_session_methods),NULL,0);
}

static int mtd_session_read_call(ipcbus_kcall*call,void*priv);
static int mtd_session_write_call(ipcbus_kcall*call,void*priv);
static int mtd_session_erase_call(ipcbus_kcall*call,void*priv);
static int mtd_session_lock_call(ipcbus_kcall*call,void*priv);
static int mtd_session_bad_block_call(ipcbus_kcall*call,void*priv);
static int mtd_session_mark_bad_call(ipcbus_kcall*call,void*priv);
static int mtd_session_sync_call(ipcbus_kcall*call,void*priv);
static int mtd_session_close_call(ipcbus_kcall*call,void*priv);

static int mtd_session_objects_create(struct mtd_session*session){
	int r;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"Device",
	   IPCBUS_PROP_READONLY,0444,session->owner_bus,NULL,
	   mtd_session_device_read,session,&session->device_prop)))return r;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"Mode",
	   IPCBUS_PROP_READONLY,0444,session->owner_bus,NULL,
	   mtd_session_mode_read,session,&session->mode_prop)))return r;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"ReadOnly",
	   IPCBUS_PROP_READONLY,0444,session->owner_bus,NULL,
	   mtd_session_read_only_read,session,&session->read_only_prop)))return r;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"Capabilities",
	   IPCBUS_PROP_READONLY,0444,session->owner_bus,NULL,
	   mtd_session_capabilities_read,session,&session->capabilities_prop)))return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"Read",0,0,0555,session->owner_bus,
		mtd_session_read_call,session,&session->read);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"Write",0,0,0555,session->owner_bus,
		mtd_session_write_call,session,&session->write);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"Erase",0,0,0555,session->owner_bus,
		mtd_session_erase_call,session,&session->erase);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"Lock",0,0,0555,session->owner_bus,
		mtd_session_lock_call,session,&session->lock);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"BadBlock",0,0,0555,session->owner_bus,
		mtd_session_bad_block_call,session,&session->bad_block);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"MarkBad",0,0,0555,session->owner_bus,
		mtd_session_mark_bad_call,session,&session->mark_bad);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"Sync",0,0,0555,session->owner_bus,
		mtd_session_sync_call,session,&session->sync);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"Close",0,0,0555,session->owner_bus,
		mtd_session_close_call,session,&session->close);
	if(r)return r;
	return 0;
}

static int mtd_session_open_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"read_only","mode"};
	struct mtd_object*object=priv;
	struct mtd_session*session;
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*mode="normal";
	bool read_only=true,present;
	char path[256];
	uint64_t token;
	mtd_info*mtd;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if(!ipcbus_kcall_capable(call,NS_CAP_SYS_ADMIN))return -EACCES;
	if((r=mtd_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if(ipcbus_view_get(request,"read_only").at&&
	   (r=mtd_arg_bool(request,"read_only",&read_only,&present)))return -r;
	if(ipcbus_view_get(request,"mode").at){
		mode=ipcbus_view_string(ipcbus_view_get(request,"mode"),NULL);
		if(!mode)return -EINVAL;
	}
	if(strcmp(mode,"normal"))return -EOPNOTSUPP;
	if(!(session=zalloc(sizeof(*session))))return -ENOMEM;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	if(object->removed||!(mtd=object->mtd)){
		mutex_unlock(&mtd_objects_lock);
		free(session);
		return -ENODEV;
	}
	if((r=mtd_get_live(mtd))){
		mutex_unlock(&mtd_objects_lock);
		free(session);
		return -r;
	}
	if(!read_only&&!(mtd->flags&MTD_WRITEABLE)){
		mtd_put_live(mtd);
		mutex_unlock(&mtd_objects_lock);
		free(session);
		return -EACCES;
	}
	token=++mtd_session_serial;
	if(!token)token=++mtd_session_serial;
	if(snprintf(path,sizeof(path),"%s/"MTD_SESSION_NAME"/%llx",
	   object->path,(unsigned long long)token)>=(int)sizeof(path)){
		mtd_put_live(mtd);
		mutex_unlock(&mtd_objects_lock);
		free(session);
		return -ENAMETOOLONG;
	}
	strlcpy(session->path,path,sizeof(session->path));
	session->instance=token;
	session->read_only=read_only;
	session->owner_bus=ipcbus_kcall_bus(call);
	session->object=object;
	session->mtd=mtd;
	if((r=mtd_session_objects_create(session))){
		mutex_unlock(&mtd_objects_lock);
		mtd_session_destroy(session);
		return -r;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,session->path);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,token);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	if(!r)r=ipcbus_kcall_watch_bus(call,mtd_session_gone,session,
		&session->watch);
	ipcbus_writer_fini(&w);
	if(r==EINVAL)r=0;
	if(r){
		mutex_unlock(&mtd_objects_lock);
		mtd_session_destroy(session);
		return -r;
	}
	session->next=object->sessions;
	object->sessions=session;
	mutex_unlock(&mtd_objects_lock);
	return 0;
}

static int mtd_session_read_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"offset_bytes","length","oob_length"};
	struct mtd_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t offset64,length64,oob64=0;
	size_t done=0,oob_done=0,len,oob_len=0;
	uint8_t*data=NULL,*oob=NULL;
	ipcbus_writer w;
	const void*out;
	size_t out_len;
	int r;
	if((r=mtd_session_enter(session)))return -r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
	if((r=mtd_check_keys(request,keys,ARRAY_SIZE(keys))))goto out;
	if((r=mtd_arg_int(request,"offset_bytes",0,INT64_MAX,&offset64)))
		goto out;
	if((r=mtd_arg_int(request,"length",0,MTD_IO_MAX,&length64)))goto out;
	if(ipcbus_view_get(request,"oob_length").at&&
	   (r=mtd_arg_int(request,"oob_length",0,UINT32_MAX,&oob64)))goto out;
	len=(size_t)length64,oob_len=(size_t)oob64;
	if((uint64_t)offset64>session->mtd->size||
	   len>(size_t)(session->mtd->size-(uint64_t)offset64)){
		r=ERANGE;goto out;
	}
	if(oob_len>session->mtd->oobsize){r=ERANGE;goto out;}
	if(len&&!(data=malloc(len))){r=ENOMEM;goto out;}
	if(oob_len&&!(oob=malloc(oob_len))){r=ENOMEM;goto out;}
	if(len&&(r=mtd_read(session->mtd,(uint64_t)offset64,len,&done,data)))
		goto out;
	if(oob_len){
		if(!session->mtd->_read_oob){r=EOPNOTSUPP;goto out;}
		if((r=mtd_read_oob(session->mtd,(uint64_t)offset64,0,oob_len,
		   &oob_done,oob)))goto out;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,data,done);
	ipcbus_write_key(&w,"oob");ipcbus_write_blob(&w,oob,oob_done);
	ipcbus_write_key(&w,"completed_bytes");ipcbus_write_int(&w,(int64_t)done);
	ipcbus_write_key(&w,"ecc_status");ipcbus_write_int(&w,0);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&out,&out_len);
	if(!r)r=ipcbus_kcall_reply(call,out,out_len);
	ipcbus_writer_fini(&w);
	r=r?-r:0;
out:
	free(data);free(oob);
	mtd_session_leave(session);
	return r?-r:0;
}

static int mtd_session_write_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"offset_bytes","data","oob"};
	struct mtd_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	const void*data=NULL,*oob=NULL;
	size_t len=0,oob_len=0,done=0;
	int64_t offset64;
	int r;
	if((r=mtd_session_enter(session)))return -r;
	if(session->read_only){r=EROFS;goto out;}
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
	if((r=mtd_check_keys(request,keys,ARRAY_SIZE(keys))))goto out;
	if((r=mtd_arg_int(request,"offset_bytes",0,INT64_MAX,&offset64)))
		goto out;
	value=ipcbus_view_get(request,"data");
	if(!value.at||!(data=ipcbus_view_blob(value,&len))){r=EINVAL;goto out;}
	if(len>MTD_IO_MAX){r=ERANGE;goto out;}
	if((uint64_t)offset64>session->mtd->size||
	   len>(size_t)(session->mtd->size-(uint64_t)offset64)){
		r=ERANGE;goto out;
	}
	if(session->mtd->writesize>1&&
	   ((uint64_t)offset64%session->mtd->writesize||
	    len%session->mtd->writesize)){r=EINVAL;goto out;}
	value=ipcbus_view_get(request,"oob");
	if(value.at&&!(oob=ipcbus_view_blob(value,&oob_len))){r=EINVAL;goto out;}
	if(oob_len>session->mtd->oobsize){r=ERANGE;goto out;}
	if(oob_len&&!session->mtd->_write_oob){r=EOPNOTSUPP;goto out;}
	if(len&&(r=mtd_write(session->mtd,(uint64_t)offset64,len,&done,data)))
		goto out;
	if(done!=len){r=EIO;goto out;}
	if(oob_len){
		if((r=mtd_write_oob(session->mtd,(uint64_t)offset64,0,oob_len,
		   &done,oob)))goto out;
		if(done!=oob_len)r=EIO;
	}
out:
	mtd_session_leave(session);
	return r?-r:0;
}

static int mtd_session_erase_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"offset_bytes","length"};
	struct mtd_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t offset64,length64;
	int r;
	if((r=mtd_session_enter(session)))return -r;
	if(session->read_only){r=EROFS;goto out;}
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
	if((r=mtd_check_keys(request,keys,ARRAY_SIZE(keys))))goto out;
	if((r=mtd_arg_int(request,"offset_bytes",0,INT64_MAX,&offset64)))
		goto out;
	if((r=mtd_arg_int(request,"length",0,INT64_MAX,&length64)))goto out;
	if((uint64_t)offset64>session->mtd->size||
	   (uint64_t)length64>session->mtd->size-(uint64_t)offset64){
		r=ERANGE;goto out;
	}
	r=mtd_erase(session->mtd,(uint64_t)offset64,(uint64_t)length64);
out:
	mtd_session_leave(session);
	return r?-r:0;
}

static int mtd_session_lock_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"offset_bytes","length","locked"};
	struct mtd_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t number;
	bool locked;
	int r;
	if((r=mtd_session_enter(session)))return -r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
	if((r=mtd_check_keys(request,keys,ARRAY_SIZE(keys))))goto out;
	if((r=mtd_arg_int(request,"offset_bytes",0,INT64_MAX,&number)))goto out;
	if((r=mtd_arg_int(request,"length",0,INT64_MAX,&number)))goto out;
	if(ipcbus_view_get(request,"locked").at&&
	   !ipcbus_view_bool(ipcbus_view_get(request,"locked"),&locked)){
		r=EINVAL;goto out;
	}
	r=EOPNOTSUPP;
out:
	mtd_session_leave(session);
	return r?-r:0;
}

static int mtd_session_bad_block_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"offset_bytes"};
	struct mtd_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t offset64;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if((r=mtd_session_enter(session)))return -r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
	if((r=mtd_check_keys(request,keys,ARRAY_SIZE(keys))))goto out;
	if((r=mtd_arg_int(request,"offset_bytes",0,INT64_MAX,&offset64)))
		goto out;
	if((uint64_t)offset64>=session->mtd->size){r=ERANGE;goto out;}
	if((r=mtd_block_isbad(session->mtd,(uint64_t)offset64))<0)goto out;
	ipcbus_writer_init(&w,NULL,0);
	if(!(r=ipcbus_write_bool(&w,r>0))){
		if(!(r=ipcbus_writer_finish(&w,&data,&len)))
			r=ipcbus_kcall_reply(call,data,len);
	}
	ipcbus_writer_fini(&w);
	r=r?-r:0;
	goto done;
out:
	r=r?-r:0;
done:
	mtd_session_leave(session);
	return r;
}

static int mtd_session_mark_bad_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"offset_bytes"};
	struct mtd_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t offset64;
	int r;
	if((r=mtd_session_enter(session)))return -r;
	if(session->read_only){r=EROFS;goto out;}
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
	if((r=mtd_check_keys(request,keys,ARRAY_SIZE(keys))))goto out;
	if((r=mtd_arg_int(request,"offset_bytes",0,INT64_MAX,&offset64)))
		goto out;
	if((uint64_t)offset64>=session->mtd->size){r=ERANGE;goto out;}
	r=mtd_block_markbad(session->mtd,(uint64_t)offset64);
out:
	mtd_session_leave(session);
	return r?-r:0;
}

static int mtd_session_sync_call(ipcbus_kcall*call,void*priv){
	struct mtd_session*session=priv;
	int r;
	(void)call;
	if((r=mtd_session_enter(session)))return -r;
	mtd_session_leave(session);
	return -EOPNOTSUPP;
}

static int mtd_session_close_call(ipcbus_kcall*call,void*priv){
	struct mtd_session*session=priv;
	int r;
	if((r=mtd_check_empty_request(call)))return -r;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	mtd_session_close_locked(session);
	mutex_unlock(&mtd_objects_lock);
	return 0;
}

static int mtd_partition_add_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"offset_bytes","size_bytes","name"};
	struct mtd_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*name;
	int64_t offset64,size64;
	mtd_info*parent;
	uint64_t offset,size;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=mtd_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=mtd_arg_int(request,"offset_bytes",0,INT64_MAX,&offset64)))
		return -r;
	if((r=mtd_arg_int(request,"size_bytes",0,INT64_MAX,&size64)))
		return -r;
	if(!(name=ipcbus_view_string(ipcbus_view_get(request,"name"),NULL))||
	   !name[0]||strchr(name,'/')||strlen(name)>=MTD_NAME_MAX)return -EINVAL;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	if(object->removed||object->partition||!(parent=object->mtd)){
		mutex_unlock(&mtd_objects_lock);
		return -ENODEV;
	}
	if((r=mtd_get_live(parent))){
		mutex_unlock(&mtd_objects_lock);
		return -r;
	}
	offset=(uint64_t)offset64;
	size=(uint64_t)size64;
	if(!size)size=parent->size-offset;
	if(offset>=parent->size||size>parent->size-offset){
		mtd_put_live(parent);
		mutex_unlock(&mtd_objects_lock);
		return -ERANGE;
	}
	if(mtd_partition_overlaps(parent,offset,size)){
		mtd_put_live(parent);
		mutex_unlock(&mtd_objects_lock);
		return -EEXIST;
	}
	mutex_unlock(&mtd_objects_lock);
	r=mtd_add_partition(parent,name,offset,size,false,NULL);
	mtd_put_live(parent);
	return r?-r:0;
}

static int mtd_partition_remove_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"device"};
	struct mtd_object*object=priv,*part;
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*path;
	mtd_info*parent,*mtd;
	int index,r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=mtd_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if(!(path=ipcbus_view_string(ipcbus_view_get(request,"device"),NULL)))
		return -EINVAL;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	if(object->removed||object->partition||!(parent=object->mtd)){
		mutex_unlock(&mtd_objects_lock);
		return -ENODEV;
	}
	if(!(part=mtd_object_find_path_locked(path))||part->parent!=object||
	   !part->partition||!(mtd=part->mtd)){
		mutex_unlock(&mtd_objects_lock);
		return -ENODEV;
	}
	index=mtd->index;
	if((r=mtd_get_live(parent))){
		mutex_unlock(&mtd_objects_lock);
		return -r;
	}
	mutex_unlock(&mtd_objects_lock);
	r=mtd_del_partition(parent,index);
	mtd_put_live(parent);
	return r?-r:0;
}

#define MTD_OBJECT_CREATE(_what,_call) do{ \
	if((r=(_call))){ \
		log_error("mtd ipcbus: %s: %s",_what,strerror(r)); \
		goto fail; \
	} \
}while(0)

static void mtd_object_destroy_props(struct mtd_object*object){
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kmethod_destroy(object->remove_partition);
	object->remove_partition=NULL;
	ipcbus_kmethod_destroy(object->add_partition);object->add_partition=NULL;
	ipcbus_kmethod_destroy(object->snapshot);object->snapshot=NULL;
	ipcbus_kmethod_destroy(object->open);object->open=NULL;
	ipcbus_kproperty_destroy(object->capabilities);object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->generation_prop);
	object->generation_prop=NULL;
	ipcbus_kproperty_destroy(object->partitions);object->partitions=NULL;
	ipcbus_kproperty_destroy(object->ecc);object->ecc=NULL;
	ipcbus_kproperty_destroy(object->regions);object->regions=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
}

static int mtd_object_create(struct mtd_object*object,mtd_info*mtd,
	struct mtd_object*parent){
	int r;
	strlcpy(object->name,mtd->name,sizeof(object->name));
	object->instance=++mtd_object_serial;
	if(!object->instance)object->instance=++mtd_object_serial;
	object->generation=1;
	object->partition=mtd->parent!=NULL;
	object->parent=parent;
	object->mtd=mtd;
	if(kobject_bus_path(object->path,sizeof(object->path),MTD_OBJECT_PATH,
	   object->name))return ENAMETOOLONG;
	MTD_OBJECT_CREATE("Info",ipcbus_kproperty_create_lazy(object->path,
		"Info",IPCBUS_PROP_READONLY,0444,NULL,mtd_info_read,object,
		&object->info));
	MTD_OBJECT_CREATE("Regions",ipcbus_kproperty_create_lazy(object->path,
		"Regions",IPCBUS_PROP_READONLY,0444,NULL,mtd_regions_read,object,
		&object->regions));
	MTD_OBJECT_CREATE("Ecc",ipcbus_kproperty_create_lazy(object->path,
		"Ecc",IPCBUS_PROP_READONLY,0444,NULL,mtd_ecc_read,object,
		&object->ecc));
	MTD_OBJECT_CREATE("Partitions",ipcbus_kproperty_create_lazy(
		object->path,"Partitions",IPCBUS_PROP_READONLY,0444,NULL,
		mtd_partitions_read,object,&object->partitions));
	MTD_OBJECT_CREATE("Generation",ipcbus_kproperty_create_lazy(
		object->path,"Generation",IPCBUS_PROP_READONLY,0444,NULL,
		mtd_generation_read,object,&object->generation_prop));
	MTD_OBJECT_CREATE("Capabilities",ipcbus_kproperty_create_lazy(
		object->path,"Capabilities",IPCBUS_PROP_READONLY,0444,NULL,
		mtd_object_capabilities_read,object,&object->capabilities));
	MTD_OBJECT_CREATE("Open",ipcbus_kmethod_create_group(object->path,"Open",0,0,0700,
		mtd_session_open_call,object,&object->open));
	MTD_OBJECT_CREATE("Snapshot",ipcbus_kmethod_create_group(object->path,"Snapshot",0,0,0555,
		mtd_snapshot_call,object,&object->snapshot));
	MTD_OBJECT_CREATE("AddPartition",ipcbus_kmethod_create_group(object->path,"AddPartition",0,0,0700,
		mtd_partition_add_call,object,&object->add_partition));
	MTD_OBJECT_CREATE("RemovePartition",ipcbus_kmethod_create_group(object->path,"RemovePartition",0,0,0700,
		mtd_partition_remove_call,object,&object->remove_partition));
	MTD_OBJECT_CREATE("Changed",ipcbus_kchannel_create_mode(object->path,
		"Changed",0444,&object->changed));
	return 0;
fail:
	mtd_object_destroy_props(object);
	return r;
}

static int mtd_root_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	static const char*const properties[]={"Count","Generation"};
	static const char*const methods[]={"ListPage"};
	(void)read;(void)priv;
	return mtd_write_capabilities(w,properties,ARRAY_SIZE(properties),
		methods,ARRAY_SIZE(methods),NULL,0);
}

static int mtd_objects_init(void){
	int r=0;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	if(mtd_objects_ready)goto out;
	if((r=ipcbus_kproperty_create_lazy(MTD_OBJECT_PATH,"Capabilities",
	   IPCBUS_PROP_READONLY,0444,NULL,mtd_root_capabilities_read,NULL,
	   &mtd_root_capabilities)))goto fail;
	if((r=ipcbus_collection_init(&mtd_root,MTD_OBJECT_PATH)))goto fail;
	mtd_objects_ready=true;
out:
	mutex_unlock(&mtd_objects_lock);
	return r;
fail:
	if(mtd_root_capabilities)
		ipcbus_kproperty_destroy(mtd_root_capabilities);
	mtd_root_capabilities=NULL;
	ipcbus_collection_destroy(&mtd_root);
	mutex_unlock(&mtd_objects_lock);
	return r;
}

void mtd_objects_added(mtd_info*mtd){
	static const char*const self_changed[]={"Info","Generation"};
	static const char*const parent_changed[]={"Partitions","Generation"};
	struct mtd_object*object,*parent=NULL;
	bool changed_parent=false;
	int r;
	if(!mtd)return;
	if((r=mtd_objects_init())){
		log_error("mtd ipcbus namespace unavailable: %s",strerror(r));
		return;
	}
	if(!(object=zalloc(sizeof(*object)))){
		log_error("cannot allocate MTD object");
		return;
	}
	mutex_lock_uninterruptible(&mtd_objects_lock);
	if(mtd->parent)parent=mtd_object_find_mtd_locked(mtd->parent);
	if((r=mtd_object_create(object,mtd,parent)))goto fail;
	object->next=mtd_objects;
	mtd_objects=object;
	if((r=ipcbus_collection_add(&mtd_root,object->path,
	   (uint32_t)object->instance)))goto fail_list;
	if(parent){
		__atomic_add_fetch(&parent->generation,1,__ATOMIC_ACQ_REL);
		changed_parent=true;
	}
	mutex_unlock(&mtd_objects_lock);
	for(size_t i=0;i<ARRAY_SIZE(self_changed);i++)
		mtd_event(object,self_changed[i]);
	if(changed_parent)for(size_t i=0;i<ARRAY_SIZE(parent_changed);i++)
		mtd_event(parent,parent_changed[i]);
	return;
fail_list:
	{
		struct mtd_object**link=&mtd_objects;
		while(*link&&*link!=object)link=&(*link)->next;
		if(*link)*link=object->next;
	}
fail:
	mutex_unlock(&mtd_objects_lock);
	mtd_object_destroy_props(object);
	free(object);
}

void mtd_objects_removed(mtd_info*mtd){
	static const char*const parent_changed[]={"Partitions","Generation"};
	struct mtd_object*object,*parent=NULL;
	bool changed_parent=false;
	if(!mtd)return;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	if(!(object=mtd_object_find_mtd_locked(mtd)))goto out;
	object->removed=true;
	object->mtd=NULL;
	parent=object->parent;
	ipcbus_collection_remove(&mtd_root,object->path);
	if(parent){
		__atomic_add_fetch(&parent->generation,1,__ATOMIC_ACQ_REL);
		changed_parent=true;
	}
	mutex_unlock(&mtd_objects_lock);
	mtd_object_destroy_props(object);
	if(changed_parent)for(size_t i=0;i<ARRAY_SIZE(parent_changed);i++)
		mtd_event(parent,parent_changed[i]);
	return;
out:
	mutex_unlock(&mtd_objects_lock);
}

void mtd_objects_changed(mtd_info*mtd){
	static const char*const changed[]={"Partitions","Generation"};
	struct mtd_object*object;
	if(!mtd)return;
	mutex_lock_uninterruptible(&mtd_objects_lock);
	if(!(object=mtd_object_find_mtd_locked(mtd)))goto out;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	mutex_unlock(&mtd_objects_lock);
	for(size_t i=0;i<ARRAY_SIZE(changed);i++)mtd_event(object,changed[i]);
	return;
out:
	mutex_unlock(&mtd_objects_lock);
}

static int mtd_objects_prepare(void){
	return mtd_objects_init();
}
REGISTER_IPCBUS_NAMESPACE(mtd_objects,MTD_OBJECT_PATH,mtd_objects_prepare);

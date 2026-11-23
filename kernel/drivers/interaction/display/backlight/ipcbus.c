// SPDX-License-Identifier: GPL-2.0-or-later
/* Backlight brightness and power state on ipcbus. */

#define TAG "backlight-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/interaction/display/backlight.h>
#include<kernel/task/sync.h>
#include<aux/permissions.h>

#define BL_BUS_PATH "/kernel/display/backlight"
#define BL_PATH_MAX 160U

struct bl_object{
	backlight_device*backlight;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t generation;
	uint64_t sequence;
	char path[BL_PATH_MAX];
	ipcbus_kproperty*device_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*brightness;
	ipcbus_kproperty*actual;
	ipcbus_kproperty*power;
	ipcbus_kproperty*capabilities;
	ipcbus_kchannel*changed;
	bool removed;
};

static mutex bl_lock=mutex_initiator("backlight-ipcbus");
static spinlock bl_publish_lock=spinlock_initiator;
static ipcbus_collection bl_root;
static bool bl_root_ready;
static uint32_t bl_last_instance;

static struct bl_object*bl_get(backlight_device*backlight){
	struct bl_object*object;
	uintn_t flags;
	if(!backlight)return NULL;
	flags=spinlock_lock_irqsave(&bl_publish_lock);
	object=__atomic_load_n(&backlight->ipcbus,__ATOMIC_ACQUIRE);
	if(!object)goto out;
	spinlock_lock(&object->ref_lock);
	if(object->removed){
		spinlock_unlock(&object->ref_lock);
		object=NULL;
		goto out;
	}
	object->refs++;
	spinlock_unlock(&object->ref_lock);
out:
	spinlock_unlock_irqrestore(&bl_publish_lock,flags);
	return object;
}

static void bl_put(struct bl_object*object){
	bool wake=false,free_object=false;
	if(!object)return;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->ref_lock);
	if(wake)wait_queue_wake_all(&object->refs_wait);
	if(free_object)free(object);
}

static int bl_device_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct bl_object*object=priv;
	char path[BL_PATH_MAX];
	(void)read;
	if(!object->backlight->dev||kobject_bus_path(path,sizeof(path),
	   "/kernel/device",object->backlight->dev->id))return ENODATA;
	return ipcbus_write_string(w,path);
}

static int bl_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct bl_object*object=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");
	ipcbus_write_string(w,object->backlight->name);
	ipcbus_write_key(w,"type");
	switch(object->backlight->type){
		case BACKLIGHT_RAW:ipcbus_write_string(w,"raw");break;
		case BACKLIGHT_PLATFORM:ipcbus_write_string(w,"platform");break;
		case BACKLIGHT_FIRMWARE:ipcbus_write_string(w,"firmware");break;
		default:ipcbus_write_null(w);break;
	}
	ipcbus_write_key(w,"max_brightness");
	ipcbus_write_int(w,object->backlight->max_brightness);
	ipcbus_write_key(w,"panel_output");
	ipcbus_write_bool(w,__atomic_load_n(&object->backlight->panel_links,__ATOMIC_ACQUIRE)!=0);
	ipcbus_write_map_end(w);
	return w->error;
}

static int bl_brightness_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct bl_object*object=priv;
	unsigned value;
	int r;
	(void)read;
	if((r=backlight_get_brightness(object->backlight,&value)))
		return r;
	return ipcbus_write_int(w,value);
}

static int bl_actual_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct bl_object*object=priv;
	unsigned value;
	int r;
	(void)read;
	if(!object->backlight->ops->get_brightness)return ipcbus_write_null(w);
	if((r=backlight_get_brightness(object->backlight,&value)))
		return r;
	return ipcbus_write_int(w,value);
}

static int bl_power_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct bl_object*object=priv;
	(void)read;
	return ipcbus_write_string(w,object->backlight->enabled?"on":"off");
}

static int bl_capabilities_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct bl_object*object=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"brightness");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"actual_brightness");
	ipcbus_write_bool(w,object->backlight->ops->get_brightness!=NULL);
	ipcbus_write_key(w,"power");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_map_end(w);
	return w->error;
}

static int bl_brightness_review(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,void*priv){
	struct bl_object*object=priv;
	int64_t brightness;
	int r;
	(void)prop;
	if(!sender||sender->uid!=0||!sender->bus)return -EACCES;
	if(!value.at||ipcbus_view_type(value)!=IPCBUS_TYPE_INTEGER)return -EINVAL;
	if(!ipcbus_view_int(value,&brightness))return -EINVAL;
	if(brightness<0||
	   brightness>(int64_t)object->backlight->max_brightness)return -ERANGE;
	if((r=backlight_set_brightness(object->backlight,
	   (unsigned)brightness)))return -r;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	return 0;
}

void backlight_ipcbus_changed(backlight_device*backlight,bool route_changed){
	struct bl_object*object=bl_get(backlight);
	ipcbus_writer w;
	const void*data;
	size_t length;
	unsigned bright=0;
	if(!object)return;
	if(route_changed)ipcbus_collection_invalidate(&bl_root);
	(void)backlight_get_brightness(backlight,&bright);
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,MIN(__atomic_add_fetch(&object->sequence,1,
		__ATOMIC_ACQ_REL),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"monotonic_ns");
	ipcbus_write_int(&w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"brightness");ipcbus_write_int(&w,bright);
	ipcbus_write_key(&w,"power");
	ipcbus_write_string(&w,backlight->enabled?"on":"off");
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&object->changed)
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
	bl_put(object);
}

static int bl_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&bl_lock);
	if(!bl_root_ready){
		if(!(r=ipcbus_collection_init(&bl_root,BL_BUS_PATH)))
			bl_root_ready=true;
	}
	mutex_unlock(&bl_lock);
	return r;
}

static void bl_members_destroy(struct bl_object*object){
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kproperty_destroy(object->capabilities);
	object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->power);object->power=NULL;
	ipcbus_kproperty_destroy(object->actual);object->actual=NULL;
	ipcbus_kproperty_destroy(object->brightness);object->brightness=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
	ipcbus_kproperty_destroy(object->device_prop);object->device_prop=NULL;
}

void backlight_ipcbus_register(backlight_device*backlight){
	struct bl_object*object=NULL;
	uint32_t instance;
	int r=0;
	if(!backlight)return;
	if((r=bl_root_prepare()))goto fail;
	if(!(object=zalloc(sizeof(*object)))){r=ENOMEM;goto fail;}
	object->backlight=backlight;
	object->refs=1;
	object->generation=1;
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("backlight-ipcbus-refs");
	mutex_lock_uninterruptible(&bl_lock);
	if(bl_last_instance==UINT32_MAX)r=EOVERFLOW;
	else instance=++bl_last_instance;
	mutex_unlock(&bl_lock);
	if(r)goto fail;
	snprintf(object->path,sizeof(object->path),BL_BUS_PATH "/%u",instance);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Device",
		IPCBUS_PROP_READONLY,0444,NULL,bl_device_read,object,
		&object->device_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,bl_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Brightness",
		IPCBUS_PROP_REVIEW,IPCBUS_SYSTEM_ONLY|0644,bl_brightness_review,bl_brightness_read,
		object,&object->brightness);
	if(!r)r=ipcbus_kproperty_set_perm(object->brightness,0,AUX_BACKLIGHT_GID,
		0664,NULL,0);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"ActualBrightness",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,bl_actual_read,object,
		&object->actual);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Power",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,bl_power_read,object,
		&object->power);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Capabilities",
		IPCBUS_PROP_READONLY,0444,NULL,bl_capabilities_read,object,
		&object->capabilities);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",IPCBUS_SYSTEM_ONLY|0444,
		&object->changed);
	if(r)goto fail;
	__atomic_store_n(&backlight->ipcbus,object,__ATOMIC_RELEASE);
	if((r=ipcbus_collection_add(&bl_root,object->path,instance))){
		backlight_ipcbus_unregister(backlight);
		object=NULL;
		goto fail;
	}
	return;
fail:
	if(object){
		bl_members_destroy(object);
		free(object);
	}
	if(r)log_warn("backlight ipcbus: cannot publish %s: %s",
		backlight->name,strerror(r));
}

void backlight_ipcbus_unregister(backlight_device*backlight){
	struct bl_object*object;
	uintn_t flags;
	if(!backlight)return;
	flags=spinlock_lock_irqsave(&bl_publish_lock);
	object=__atomic_exchange_n(&backlight->ipcbus,NULL,__ATOMIC_ACQ_REL);
	if(!object){
		spinlock_unlock_irqrestore(&bl_publish_lock,flags);
		return;
	}
	spinlock_lock(&object->ref_lock);
	object->removed=true;
	spinlock_unlock(&object->ref_lock);
	spinlock_unlock_irqrestore(&bl_publish_lock,flags);
	ipcbus_collection_remove(&bl_root,object->path);
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,
			&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
	bl_members_destroy(object);
	bl_put(object);
}

REGISTER_IPCBUS_NAMESPACE(backlight,BL_BUS_PATH,bl_root_prepare);

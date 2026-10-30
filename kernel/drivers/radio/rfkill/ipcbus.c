/* SPDX-License-Identifier: GPL-2.0-only */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/radio/rfkill.h>
#include<kernel/task/sync.h>

#define RFKILL_BUS_MAX 64U
#define RFKILL_BUS_PATH "/kernel/rfkill"

static spinlock rfkill_bus_lock=spinlock_initiator;
static ipcbus_kproperty*items_prop;
static ipcbus_kproperty*generation_prop;
static ipcbus_kchannel*events;
static ipcbus_kmethod*set_blocked;
static uint64_t generation=1;
static bool ready;
static bool prepared;
static mutex prepare_lock=mutex_initiator("rfkill-ipcbus-prepare");

static int rfkill_items_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	rfkill_info items[RFKILL_BUS_MAX];
	size_t count=rfkill_snapshot(items,ARRAY_SIZE(items));
	(void)read;(void)priv;
	if(count>ARRAY_SIZE(items))return ENOSPC;
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"id");
		ipcbus_write_int(w,items[i].id);
		ipcbus_write_key(w,"name");
		ipcbus_write_string(w,items[i].name);
		ipcbus_write_key(w,"type");
		ipcbus_write_string(w,rfkill_type_name(items[i].type));
		ipcbus_write_key(w,"soft");
		ipcbus_write_bool(w,items[i].blocked);
		ipcbus_write_key(w,"hard");
		ipcbus_write_bool(w,false);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return 0;
}

static int rfkill_generation_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	spinlock_lock(&rfkill_bus_lock);
	ipcbus_write_int(w,generation);
	spinlock_unlock(&rfkill_bus_lock);
	return 0;
}

static void rfkill_publish(rfkill*rfk,const char*kind){
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!__atomic_load_n(&ready,__ATOMIC_ACQUIRE))return;
	spinlock_lock(&rfkill_bus_lock);
	generation++;
	if(!generation)generation=1;
	uint64_t current=generation;
	spinlock_unlock(&rfkill_bus_lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");
	ipcbus_write_int(&w,current);
	ipcbus_write_key(&w,"id");
	ipcbus_write_int(&w,rfk->id);
	ipcbus_write_key(&w,"kind");
	ipcbus_write_string(&w,kind);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length)&&events)
		(void)ipcbus_kchannel_send(events,data,length);
	ipcbus_writer_fini(&w);
}

void rfkill_ipcbus_added(rfkill*rfk){
	rfkill_publish(rfk,"added");
}

void rfkill_ipcbus_removed(rfkill*rfk){
	rfkill_publish(rfk,"removed");
}

void rfkill_ipcbus_changed(rfkill*rfk){
	rfkill_publish(rfk,"changed");
}

static int rfkill_set_blocked(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t id;
	bool blocked;
	rfkill*found;
	uid_t uid=0;
	int r;
	(void)priv;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(request,"id"),&id)||
	   id<=0||id>UINT_MAX||
	   !ipcbus_view_bool(ipcbus_view_get(request,"blocked"),&blocked))
		return EINVAL;
	found=rfkill_find_by_id((unsigned)id);
	if(!found)return ENODEV;
	r=rfkill_set_block(found,blocked);
	(void)rfkill_put(found);
	if(r)return r;
	return 0;
}

static int rfkill_bus_init(void){
	int r;
	mutex_lock_uninterruptible(&prepare_lock);
	if(prepared){r=0;goto done;}
	r=ipcbus_kproperty_create_lazy(RFKILL_BUS_PATH,"Items",
		IPCBUS_PROP_READONLY,0444,NULL,rfkill_items_read,NULL,
		&items_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(RFKILL_BUS_PATH,"Generation",
		IPCBUS_PROP_READONLY,0444,NULL,rfkill_generation_read,NULL,
		&generation_prop);
	if(!r)r=ipcbus_kchannel_create(RFKILL_BUS_PATH,"Events",&events);
	if(!r)r=ipcbus_kmethod_create(RFKILL_BUS_PATH,"SetBlocked",
		rfkill_set_blocked,NULL,&set_blocked);
	if(!r)r=ipcbus_kchannel_set_perm(events,0,0,0444,NULL,0);
	if(!r)r=ipcbus_kmethod_set_perm(set_blocked,0,0,0500,NULL,0);
	if(r){
		log_error("rfkill ipcbus: %s",strerror(r));
		ipcbus_kmethod_destroy(set_blocked);
		ipcbus_kproperty_destroy(items_prop);
		ipcbus_kproperty_destroy(generation_prop);
		ipcbus_kchannel_destroy(events);
		items_prop=NULL;
		generation_prop=NULL;
		events=NULL;
		set_blocked=NULL;
		goto done;
	}
	prepared=true;
	__atomic_store_n(&ready,true,__ATOMIC_RELEASE);
done:
	mutex_unlock(&prepare_lock);
	return r;
}
REGISTER_IPCBUS_NAMESPACE(rfkill,RFKILL_BUS_PATH,rfkill_bus_init);

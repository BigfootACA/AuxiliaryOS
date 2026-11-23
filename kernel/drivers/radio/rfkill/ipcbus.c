// SPDX-License-Identifier: GPL-2.0-or-later
/* Per-radio rfkill state on ipcbus. */

#define TAG "rfkill-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/radio/rfkill.h>
#include<kernel/task/workqueue.h>

#define RFKILL_BUS_PATH "/kernel/radio/rfkill"
#define RFKILL_PATH_MAX 160U

struct rfk_object{
	rfkill*rfk;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t sequence;
	work_struct changed_work;
	char path[RFKILL_PATH_MAX];
	ipcbus_kproperty*info;
	ipcbus_kproperty*index;
	ipcbus_kproperty*soft;
	ipcbus_kproperty*hard;
	ipcbus_kproperty*blocked;
	ipcbus_kchannel*changed;
	bool pending;
	bool removed;
};

struct rfk_index{
	device*dev;
	unsigned next;
	unsigned live;
	struct rfk_index*link;
};

static mutex rfk_lock=mutex_initiator("rfkill-ipcbus");
static mutex rfk_index_lock=mutex_initiator("rfkill-ipcbus-index");
static spinlock rfk_publish_lock=spinlock_initiator;
static ipcbus_collection rfk_root;
static struct rfk_index*rfk_indexes;
static bool rfk_root_ready;

static int rfk_index_alloc(device*dev,unsigned*index){
	struct rfk_index*entry;
	if(!dev||!dev->id[0]||!index)return EINVAL;
	mutex_lock_uninterruptible(&rfk_index_lock);
	for(entry=rfk_indexes;entry&&entry->dev!=dev;entry=entry->link);
	if(!entry){
		if(!(entry=zalloc(sizeof(*entry)))){
			mutex_unlock(&rfk_index_lock);
			return ENOMEM;
		}
		entry->dev=dev;
		entry->link=rfk_indexes;
		rfk_indexes=entry;
	}
	*index=entry->next++;
	entry->live++;
	mutex_unlock(&rfk_index_lock);
	return 0;
}

static void rfk_index_release(device*dev){
	struct rfk_index**link,*entry;
	if(!dev)return;
	mutex_lock_uninterruptible(&rfk_index_lock);
	for(link=&rfk_indexes;*link&&(*link)->dev!=dev;link=&(*link)->link);
	entry=*link;
	if(entry&&entry->live&&!--entry->live){
		*link=entry->link;
		free(entry);
	}
	mutex_unlock(&rfk_index_lock);
}

static struct rfk_object*rfk_get(rfkill*rfk){
	struct rfk_object*object;
	uintn_t flags;
	if(!rfk)return NULL;
	flags=spinlock_lock_irqsave(&rfk_publish_lock);
	object=__atomic_load_n(&rfk->ipcbus,__ATOMIC_ACQUIRE);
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
	spinlock_unlock_irqrestore(&rfk_publish_lock,flags);
	return object;
}

static void rfk_put(struct rfk_object*object){
	bool wake=false,free_object=false;
	if(!object)return;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->ref_lock);
	if(wake)wait_queue_wake_all(&object->refs_wait);
	if(free_object)free(object);
}

static int rfk_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct rfk_object*object=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,object->rfk->name);
	ipcbus_write_key(w,"type");
	ipcbus_write_string(w,rfkill_type_name(object->rfk->type));
	ipcbus_write_map_end(w);
	return w->error;
}

static int rfk_index_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct rfk_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,object->rfk->id);
}

static int rfk_soft_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct rfk_object*object=priv;
	bool blocked;
	int r;
	(void)read;
	if((r=rfkill_get_soft_blocked(object->rfk,&blocked)))return r;
	return ipcbus_write_bool(w,blocked);
}

static int rfk_hard_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct rfk_object*object=priv;
	bool blocked;
	int r;
	(void)read;
	if((r=rfkill_get_hard_blocked(object->rfk,&blocked)))return r;
	return ipcbus_write_bool(w,blocked);
}

static int rfk_blocked_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct rfk_object*object=priv;
	bool blocked;
	int r;
	(void)read;
	if((r=rfkill_get_blocked(object->rfk,&blocked)))return r;
	return ipcbus_write_bool(w,blocked);
}

static int rfk_soft_review(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,
	void*priv){
	struct rfk_object*object=priv;
	bool blocked;
	int r;
	(void)prop;(void)sender;
	if(!ipcbus_view_bool(value,&blocked))return -EINVAL;
	if((r=rfkill_set_block(object->rfk,blocked)))return -r;
	return 0;
}

static int rfk_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&rfk_lock);
	if(!rfk_root_ready){
		if(!(r=ipcbus_collection_init_system(&rfk_root,RFKILL_BUS_PATH)))
			rfk_root_ready=true;
	}
	mutex_unlock(&rfk_lock);
	return r;
}

static void rfk_send_changed(struct rfk_object*object){
	ipcbus_writer w;
	const void*data;
	size_t length;
	bool soft=false,hard=false,blocked=false;
	int r;
	spinlock_lock(&object->ref_lock);
	object->pending=false;
	spinlock_unlock(&object->ref_lock);
	r=rfkill_get_soft_blocked(object->rfk,&soft);
	if(!r)r=rfkill_get_hard_blocked(object->rfk,&hard);
	if(!r)r=rfkill_get_blocked(object->rfk,&blocked);
	if(r)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,MIN(__atomic_add_fetch(&object->sequence,1,
		__ATOMIC_ACQ_REL),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"monotonic_ns");
	ipcbus_write_int(&w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"soft");ipcbus_write_bool(&w,soft);
	ipcbus_write_key(&w,"hard");ipcbus_write_bool(&w,hard);
	ipcbus_write_key(&w,"blocked");ipcbus_write_bool(&w,blocked);
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&object->changed)
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
}

static void rfk_changed_work(work_struct*work){
	struct rfk_object*object=container_of_work(work,struct rfk_object,
		changed_work);
	rfk_send_changed(object);
}

void rfkill_ipcbus_changed(rfkill*rfk){
	struct rfk_object*object=rfk_get(rfk);
	if(!object)return;
	spinlock_lock(&object->ref_lock);
	if(!object->removed&&!object->pending){
		object->pending=true;
		if(!schedule_work(&object->changed_work))object->pending=false;
	}
	spinlock_unlock(&object->ref_lock);
	rfk_put(object);
}

static void rfk_members_destroy(struct rfk_object*object){
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kproperty_destroy(object->blocked);object->blocked=NULL;
	ipcbus_kproperty_destroy(object->hard);object->hard=NULL;
	ipcbus_kproperty_destroy(object->soft);object->soft=NULL;
	ipcbus_kproperty_destroy(object->index);object->index=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
}

void rfkill_ipcbus_register(rfkill*rfk){
	struct rfk_object*object=NULL;
	unsigned index;
	char base[RFKILL_PATH_MAX];
	int r=0;
	if(!rfk||!rfk->dev||!rfk->dev->id[0])return;
	if(rfk->ipcbus)return;
	if((r=rfk_root_prepare()))goto fail;
	if((r=rfk_index_alloc(rfk->dev,&index)))goto fail;
	if((r=kobject_bus_path(base,sizeof(base),RFKILL_BUS_PATH,rfk->dev->id)))
		goto fail_index;
	if(!(object=zalloc(sizeof(*object)))){r=ENOMEM;goto fail_index;}
	object->rfk=rfk;
	object->refs=1;
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("rfkill-ipcbus-refs");
	INIT_WORK(&object->changed_work,rfk_changed_work);
	if(snprintf(object->path,sizeof(object->path),"%s/radio%u",base,index)>=
	   (int)sizeof(object->path)){r=ENAMETOOLONG;goto fail;}
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,rfk_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Index",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,rfk_index_read,object,
		&object->index);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"SoftBlocked",
		IPCBUS_PROP_REVIEW,IPCBUS_SYSTEM_ONLY|0644,rfk_soft_review,rfk_soft_read,object,
		&object->soft);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"HardBlocked",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,rfk_hard_read,object,
		&object->hard);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Blocked",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,rfk_blocked_read,object,
		&object->blocked);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",IPCBUS_SYSTEM_ONLY|0444,
		&object->changed);
	if(r)goto fail;
	if((r=ipcbus_collection_add(&rfk_root,object->path,index)))goto fail;
	strlcpy(rfk->ipcbus_path,object->path,sizeof(rfk->ipcbus_path));
	__atomic_store_n(&rfk->ipcbus,object,__ATOMIC_RELEASE);
	return;
fail:
	if(object){
		if(object->path[0])ipcbus_collection_remove(&rfk_root,object->path);
		rfk_members_destroy(object);
		free(object);
	}
fail_index:
	rfk_index_release(rfk->dev);
	if(r)log_warn("rfkill ipcbus: cannot publish %s: %s",rfk->name,
		strerror(r));
}

void rfkill_ipcbus_unregister(rfkill*rfk){
	struct rfk_object*object;
	device*dev;
	uintn_t flags;
	if(!rfk)return;
	dev=rfk->dev;
	rfk->ipcbus_path[0]=0;
	flags=spinlock_lock_irqsave(&rfk_publish_lock);
	object=__atomic_exchange_n(&rfk->ipcbus,NULL,__ATOMIC_ACQ_REL);
	if(!object){
		spinlock_unlock_irqrestore(&rfk_publish_lock,flags);
		return;
	}
	spinlock_lock(&object->ref_lock);
	object->removed=true;
	spinlock_unlock(&object->ref_lock);
	spinlock_unlock_irqrestore(&rfk_publish_lock,flags);
	ipcbus_collection_remove(&rfk_root,object->path);
	(void)cancel_work_sync(&object->changed_work);
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,
			&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
	rfk_members_destroy(object);
	free(object);
	rfk_index_release(dev);
}

int rfkill_ipcbus_path(rfkill*rfk,char*path,size_t size){
	if(!rfk||!path||!size)return EINVAL;
	if(!rfk->ipcbus_path[0])return ENOENT;
	return strlcpy(path,rfk->ipcbus_path,size)>=size?ENAMETOOLONG:0;
}

// SPDX-License-Identifier: GPL-2.0-or-later
/* Aggregated regulator state on ipcbus. */

#define TAG "regulator-ipcbus"
#include "regulator-private.h"
#include<errno.h>
#include<limits.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>

#define REG_BUS_PATH "/kernel/power/regulator"
#define REG_PATH_MAX 192U

struct reg_object{
	regulator_dev*rdev;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t sequence;
	char path[REG_PATH_MAX];
	ipcbus_kproperty*info;
	ipcbus_kproperty*state;
	ipcbus_kproperty*constraints;
	ipcbus_kproperty*consumers;
	ipcbus_kchannel*changed;
	bool removed;
};

struct reg_index{
	device*dev;
	unsigned next;
	unsigned live;
	struct reg_index*link;
};

static mutex reg_lock=mutex_initiator("regulator-ipcbus");
static mutex reg_index_lock=mutex_initiator("regulator-ipcbus-index");
static spinlock reg_publish_lock=spinlock_initiator;
static ipcbus_collection reg_root;
static struct reg_index*reg_indexes;
static bool reg_root_ready;

static int reg_index_alloc(device*dev,unsigned*index){
	struct reg_index*entry;
	if(!dev||!dev->id[0]||!index)return EINVAL;
	mutex_lock_uninterruptible(&reg_index_lock);
	for(entry=reg_indexes;entry&&entry->dev!=dev;entry=entry->link);
	if(!entry){
		if(!(entry=zalloc(sizeof(*entry)))){
			mutex_unlock(&reg_index_lock);
			return ENOMEM;
		}
		entry->dev=dev;
		entry->link=reg_indexes;
		reg_indexes=entry;
	}
	*index=entry->next++;
	entry->live++;
	mutex_unlock(&reg_index_lock);
	return 0;
}

static void reg_index_release(device*dev){
	struct reg_index**link,*entry;
	if(!dev)return;
	mutex_lock_uninterruptible(&reg_index_lock);
	for(link=&reg_indexes;*link&&(*link)->dev!=dev;link=&(*link)->link);
	entry=*link;
	if(entry&&entry->live&&!--entry->live){
		*link=entry->link;
		free(entry);
	}
	mutex_unlock(&reg_index_lock);
}

static struct reg_object*reg_get(regulator_dev*rdev){
	struct reg_object*object;
	uintn_t flags;
	if(!rdev)return NULL;
	flags=spinlock_lock_irqsave(&reg_publish_lock);
	object=__atomic_load_n(&rdev->ipcbus,__ATOMIC_ACQUIRE);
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
	spinlock_unlock_irqrestore(&reg_publish_lock,flags);
	return object;
}

static void reg_put(struct reg_object*object){
	bool free_object=false;
	if(!object)return;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	/* Under the lock: once it is free the removal may see the count and free the object. */
	else if(object->removed&&object->refs==1)wait_queue_wake_all(&object->refs_wait);
	spinlock_unlock(&object->ref_lock);
	if(free_object)free(object);
}

static const char*reg_mode_name(int mode){
	switch(mode){
		case REGULATOR_MODE_FAST:return "fast";
		case REGULATOR_MODE_NORMAL:return "normal";
		case REGULATOR_MODE_IDLE:return "idle";
		case REGULATOR_MODE_STANDBY:return "standby";
		default:return "unknown";
	}
}

static int reg_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct reg_object*object=priv;
	const regulator_desc*desc=object->rdev->desc;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,object->rdev->name);
	ipcbus_write_key(w,"min_uv");
	ipcbus_write_int(w,object->rdev->constraints.min_uV);
	ipcbus_write_key(w,"max_uv");
	ipcbus_write_int(w,object->rdev->constraints.max_uV);
	ipcbus_write_key(w,"always_on");
	ipcbus_write_bool(w,object->rdev->constraints.always_on);
	ipcbus_write_key(w,"boot_on");
	ipcbus_write_bool(w,object->rdev->constraints.boot_on);
	ipcbus_write_key(w,"can_set_voltage");
	ipcbus_write_bool(w,desc&&desc->ops&&desc->ops->set_voltage_sel);
	ipcbus_write_map_end(w);
	return w->error;
}

static int reg_state_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct reg_object*object=priv;
	unsigned users,mode;
	int enabled,voltage;
	(void)read;
	if((enabled=regulator_rdev_enabled(object->rdev))<0)return -enabled;
	voltage=regulator_rdev_voltage(object->rdev);
	mode=regulator_rdev_mode(object->rdev);
	mutex_lock_uninterruptible(&object->rdev->lock);
	users=object->rdev->use_count;
	mutex_unlock(&object->rdev->lock);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"enabled");ipcbus_write_bool(w,enabled!=0);
	ipcbus_write_key(w,"voltage_uv");
	if(voltage==-ENOTSUP)ipcbus_write_null(w);
	else if(voltage<0)return -voltage;
	else ipcbus_write_int(w,voltage);
	ipcbus_write_key(w,"users");ipcbus_write_int(w,users);
	ipcbus_write_key(w,"mode");ipcbus_write_string(w,reg_mode_name(mode));
	ipcbus_write_map_end(w);
	return w->error;
}

static int reg_constraints_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct reg_object*object=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"min_uv");
	ipcbus_write_int(w,object->rdev->constraints.min_uV);
	ipcbus_write_key(w,"max_uv");
	ipcbus_write_int(w,object->rdev->constraints.max_uV);
	ipcbus_write_map_end(w);
	return w->error;
}

static int reg_consumers_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct reg_object*object=priv;
	regulator*consumer;
	unsigned count=0;
	char path[REG_PATH_MAX];
	(void)read;
	mutex_lock_uninterruptible(&object->rdev->lock);
	for(consumer=object->rdev->consumers;consumer;consumer=consumer->next)
		count++;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,count);
	ipcbus_write_key(w,"devices");ipcbus_write_array_begin(w);
	for(consumer=object->rdev->consumers;consumer;consumer=consumer->next){
		if(!consumer->consumer)continue;
		if(kobject_bus_path(path,sizeof(path),"/kernel/device",
		   consumer->consumer->id))continue;
		ipcbus_write_string(w,path);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	mutex_unlock(&object->rdev->lock);
	return w->error;
}

static int reg_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&reg_lock);
	if(!reg_root_ready){
		if(!(r=ipcbus_collection_init(&reg_root,REG_BUS_PATH)))
			reg_root_ready=true;
	}
	mutex_unlock(&reg_lock);
	return r;
}

static void reg_members_destroy(struct reg_object*object){
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kproperty_destroy(object->consumers);object->consumers=NULL;
	ipcbus_kproperty_destroy(object->constraints);object->constraints=NULL;
	ipcbus_kproperty_destroy(object->state);object->state=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
}

void regulator_ipcbus_register(regulator_dev*rdev){
	struct reg_object*object=NULL;
	unsigned index;
	char base[REG_PATH_MAX];
	int r=0;
	if(!rdev||!rdev->dev||!rdev->dev->id[0])return;
	if(rdev->ipcbus)return;
	if((r=reg_root_prepare()))goto fail;
	if((r=reg_index_alloc(rdev->dev,&index)))goto fail;
	if((r=kobject_bus_path(base,sizeof(base),REG_BUS_PATH,rdev->dev->id)))
		goto fail_index;
	if(!(object=zalloc(sizeof(*object)))){r=ENOMEM;goto fail_index;}
	object->rdev=rdev;
	object->refs=1;
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("regulator-ipcbus-refs");
	if(snprintf(object->path,sizeof(object->path),"%s/regulator%u",base,
	   index)>=(int)sizeof(object->path)){r=ENAMETOOLONG;goto fail;}
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,reg_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"State",
		IPCBUS_PROP_READONLY,0444,NULL,reg_state_read,object,
		&object->state);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Constraints",
		IPCBUS_PROP_READONLY,0444,NULL,reg_constraints_read,object,
		&object->constraints);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Consumers",
		IPCBUS_PROP_READONLY,0444,NULL,reg_consumers_read,object,
		&object->consumers);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",0444,
		&object->changed);
	if(r)goto fail;
	if((r=ipcbus_collection_add(&reg_root,object->path,1)))goto fail;
	__atomic_store_n(&rdev->ipcbus,object,__ATOMIC_RELEASE);
	return;
fail:
	if(object){
		if(object->path[0])ipcbus_collection_remove(&reg_root,object->path);
		reg_members_destroy(object);
		free(object);
	}
fail_index:
	reg_index_release(rdev->dev);
	if(r)log_warn("regulator ipcbus: cannot publish %s: %s",rdev->name,
		strerror(r));
}

void regulator_ipcbus_unregister(regulator_dev*rdev){
	struct reg_object*object;
	device*dev;
	uintn_t flags;
	if(!rdev)return;
	dev=rdev->dev;
	flags=spinlock_lock_irqsave(&reg_publish_lock);
	object=__atomic_exchange_n(&rdev->ipcbus,NULL,__ATOMIC_ACQ_REL);
	if(!object){
		spinlock_unlock_irqrestore(&reg_publish_lock,flags);
		return;
	}
	spinlock_lock(&object->ref_lock);
	object->removed=true;
	spinlock_unlock(&object->ref_lock);
	spinlock_unlock_irqrestore(&reg_publish_lock,flags);
	ipcbus_collection_remove(&reg_root,object->path);
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,
			&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
	reg_members_destroy(object);
	free(object);
	reg_index_release(dev);
}

void regulator_ipcbus_changed(regulator_dev*rdev){
	struct reg_object*object=reg_get(rdev);
	ipcbus_writer w;
	const void*data;
	size_t length;
	unsigned users;
	int enabled,voltage,mode;
	if(!object)return;
	if((enabled=regulator_rdev_enabled(rdev))<0)goto out;
	voltage=regulator_rdev_voltage(rdev);
	mode=regulator_rdev_mode(rdev);
	mutex_lock_uninterruptible(&rdev->lock);
	users=rdev->use_count;
	mutex_unlock(&rdev->lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,MIN(__atomic_add_fetch(&object->sequence,1,
		__ATOMIC_ACQ_REL),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"monotonic_ns");
	ipcbus_write_int(&w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"enabled");ipcbus_write_bool(&w,enabled!=0);
	ipcbus_write_key(&w,"voltage_uv");
	if(voltage==-ENOTSUP)ipcbus_write_null(&w);
	else ipcbus_write_int(&w,voltage<0?0:voltage);
	ipcbus_write_key(&w,"users");ipcbus_write_int(&w,users);
	ipcbus_write_key(&w,"mode");
	ipcbus_write_string(&w,reg_mode_name(mode));
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&object->changed)
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
out:
	reg_put(object);
}

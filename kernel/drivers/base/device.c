/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel driver base functions
 *
 */

#define TAG "device"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<path.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<hashmap.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/spinlock.h>
#include<kernel/time/timer.h>
#include<kernel/core/driver.h>
#include<kernel/core/boot.h>
#include<kernel/core/mfd.h>
#include<kernel/mm/numa.h>
#include<kernel/core/device-handoff.h>
#include<kernel/power/power_domain.h>
#include<kernel/tty/serial.h>
#include<kernel/task/sync.h>
#include<kernel/tty/serdev.h>
#include"observation-private.h"
#include"bus-private.h"
#include"pm-private.h"
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>

list_ext*drv_devices=NULL;
static spinlock devs_lock=spinlock_initiator;

static device**device_probe_snapshot(size_t*count);
static void device_probe_snapshot_put(device**devices,size_t count);

#ifdef CONFIG_FULL_SELFTEST
void device_probe_test_hold_snapshot(completion*entered,completion*release){
	device**devices;
	size_t count;
	devices=device_probe_snapshot(&count);
	complete(entered);
	while(wait_for_completion(release))task_yield();
	device_probe_snapshot_put(devices,count);
}
#endif

#define DEVICE_ID_HASH_WIDTH 16U
#define DEVICE_ID_BUCKETS 1024U
static device*device_ids[DEVICE_ID_BUCKETS];

static void device_index_add(device*dev){
	unsigned bucket=hash_string(dev->id)%DEVICE_ID_BUCKETS;
	dev->id_hash_next=device_ids[bucket];device_ids[bucket]=dev;
	device**slot=of_node_device_slot(&dev->of);
	dev->of_hash_next=NULL;
	if(slot){
		while(*slot)slot=&(*slot)->of_hash_next;
		*slot=dev;
	}
}

static void device_index_remove(device*dev){
	unsigned bucket=hash_string(dev->id)%DEVICE_ID_BUCKETS;
	device**link=&device_ids[bucket];
	while(*link&&*link!=dev)link=&(*link)->id_hash_next;
	if(*link)*link=dev->id_hash_next;
	device**slot=of_node_device_slot(&dev->of);
	if(slot){
		while(*slot&&*slot!=dev)slot=&(*slot)->of_hash_next;
		if(*slot)*slot=dev->of_hash_next;
	}
	dev->id_hash_next=dev->of_hash_next=NULL;
}

static bool device_parent_name(device*parent,device*dev,char*name,size_t length){
	int written;
	size_t prefix;
	if(unlikely(!parent||!dev||!name||length<=DEVICE_ID_HASH_WIDTH+2U||!parent->id[0]||!of_node_is_valid(&dev->of)))return false;
	written=snprintf(name,length,"%s@%s",dev->id,parent->id);
	if(written>0&&(size_t)written<length)return true;
	prefix=length-DEVICE_ID_HASH_WIDTH-2U;
	written=snprintf(name,length,"%.*s@%016"FMT_H64,(int)prefix,dev->id,hash_string(parent->id));
	return written>0&&(size_t)written<length;
}

/* Siblings below one device can share a name in different subnodes: their node paths still differ. */
static bool device_path_name(device*dev,char*name,size_t length){
	char path[256];
	size_t prefix;
	int written;
	if(unlikely(length<=DEVICE_ID_HASH_WIDTH+2U||of_node_full_name(&dev->of,path,sizeof(path))!=0))return false;
	prefix=length-DEVICE_ID_HASH_WIDTH-2U;
	written=snprintf(name,length,"%.*s@%016"FMT_H64,(int)prefix,dev->id,hash_string(path));
	return written>0&&(size_t)written<length;
}

static void device_fill_name(device*dev){
	char*ret;
	size_t i=0;
	uint64_t base=0,len=0;
	memzero(dev->id,sizeof(dev->id));
	if(unlikely(!dev||!dev->driver))return;
	if((ret=of_read_string(&dev->of,"label",NULL))){
		strncpy(dev->id,ret,sizeof(dev->id)-1);
		free(ret);
		if(dev->id[0])return;
	}
	if((ret=of_get_name(&dev->of,NULL))){
		strncpy(dev->id,ret,sizeof(dev->id)-1);
		free(ret);
		if(dev->id[0])return;
	}
	if(dev->res&&dev->driver->id[0]){
		snprintf(
			dev->id,sizeof(dev->id)-1,"%s@%"FMT_H64,
			dev->driver->id,dev->res->base
		);
		return;
	}
	if(of_get_reg(&dev->of,i,&base,&len)){
		snprintf(
			dev->id,sizeof(dev->id)-1,"%s@%"FMT_H64,
			dev->driver->id,base
		);
		return;
	}
	if((ret=of_get_path(&dev->of,NULL))){
		path_basename(dev->id,sizeof(dev->id),ret,0);
		free(ret);
		if(dev->id[0])return;
	}
	if(dev->driver->id[0]){
		do{
			i++;
			memzero(dev->id,sizeof(dev->id));
			snprintf(
				dev->id,sizeof(dev->id)-1,
				"%s#%"FMT_S,dev->driver->id,i
			);
		}while(device_find_by_id_locked(dev->id));
		return;
	}
	do{
		i++;
		memzero(dev->id,sizeof(dev->id));
		snprintf(
			dev->id,sizeof(dev->id)-1,
			"device-%"FMT_S,i
		);
	}while(device_find_by_id_locked(dev->id));
	return;
}

static size_t device_numa_text(device*dev,char*value,size_t size){
	int used=snprintf(
		value,size,"%d\n",
		__atomic_load_n(&dev->numa_nid,__ATOMIC_RELAXED)
	);
	return used>0&&(size_t)used<size?(size_t)used:0;
}

static int device_numa_read(
	void*context,uint64_t offset,void*buffer,size_t size,size_t*done
){
	device*dev=context;
	char value[16];
	size_t total,count;
	if(!dev||!buffer||!done)return EINVAL;
	*done=0;
	if(!(total=device_numa_text(dev,value,sizeof(value))))return EOVERFLOW;
	if(offset<total){
		count=MIN(size,total-(size_t)offset);
		memcpy(buffer,value+(size_t)offset,count);
		*done=count;
	}
	return 0;
}

static int device_numa_size(void*context,size_t*size){
	device*dev=context;
	char value[16];
	if(!dev||!size)return EINVAL;
	if(!(*size=device_numa_text(dev,value,sizeof(value))))return EOVERFLOW;
	return 0;
}

static char*device_sysfs_path(const device*dev){
	const device*chain[32];
	size_t count=0,length=strlen("/devices/platform"),used;
	if(!dev)return NULL;
	for(const device*at=dev;at&&at!=drv_system;at=at->parent){
		if(count>=ARRAY_SIZE(chain)||!at->id[0]||strchr(at->id,'/'))return NULL;
		for(size_t i=0;i<count;i++)
			if(chain[i]==at)return NULL;
		chain[count++]=at;
	}
	if(!count)return NULL;
	for(size_t i=count;i;i--){
		size_t id_length=strlen(chain[i-1]->id);
		if(id_length>SIZE_MAX-length-1U)return NULL;
		length+=1U+id_length;
	}
	if(strlen("/numa_node")>SIZE_MAX-length-1U)return NULL;
	length+=strlen("/numa_node")+1U;
	char*path=malloc(length);
	if(!path)return NULL;
	used=strlcpy(path,"/devices/platform",length);
	for(size_t i=count;i;i--){
		const device*at=chain[i-1];
		path[used++]='/';
		strcpy(path+used,at->id);
		used+=strlen(at->id);
	}
	strcpy(path+used,"/numa_node");
	return path;
}

static void device_numa_sysfs_register(device*dev){
	int r;
	char*path;
	if(!dev||dev->numa_sysfs||dev->numa_nid==NUMA_NO_NODE)return;
	if(!(path=device_sysfs_path(dev)))return;
	dev->numa_path=path;
	dev->numa_attribute.path=dev->numa_path;
	dev->numa_attribute.mode=0444;
	dev->numa_attribute.context=dev;
	dev->numa_attribute.read=device_numa_read;
	dev->numa_attribute.get_size=device_numa_size;
	r=sysfs_register_attribute(&dev->numa_attribute);
	if(r){
		free(dev->numa_path);
		dev->numa_path=NULL;
		log_warn("%s: cannot publish numa_node: %d",dev->id,r);
	}
	else dev->numa_sysfs=true;
}

static void device_numa_sysfs_unregister(device*dev){
	if(!dev||!dev->numa_sysfs)return;
	if(sysfs_unregister_attribute(&dev->numa_attribute)==0){
		dev->numa_sysfs=false;
		free(dev->numa_path);
		dev->numa_path=NULL;
	}else log_warn("%s: cannot retire numa_node",dev->id);
}

int device_fill_of_node_locked(device*dev,of_node*node){
	size_t i;
	uint64_t base=0,len=0;
	if(unlikely(!dev||!dev->driver||!of_node_is_valid(node)))RET(EINVAL);
	memcpy(&dev->of,node,sizeof(of_node));
	dev->numa_nid=of_node_to_nid(node);
	if(!dev->id[0])device_fill_name(dev);
	if(dev->driver->features.mmio)
		for(i=0;of_get_reg(node,i,&base,&len);i++)
			if(!device_mem_add_locked(dev,base,len))EXRET(ENOMEM);
	RET(0);
}
spinlock_lock_func(
	device_fill_of_node,int,(device*dev,of_node*node),
	(dev,node),&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

int device_fill_of_node_physical_locked(device *dev, of_node *node)
{
	uint64_t base, length;
	int r, count;

	if (!dev || !dev->driver || !of_node_is_valid(node))
		return SETERR(EINVAL);
	if (dev->res)
		return SETERR(EBUSY);
	memcpy(&dev->of, node, sizeof(*node));
	dev->numa_nid=of_node_to_nid(node);
	if (!dev->id[0])
		device_fill_name(dev);
	dev->features.physical_resources = true;
	if (!dev->driver->features.mmio)
		RET(0);
	/* Validate every translation before creating MMIO mappings. */
	for (count = 0; of_get_reg(node, count, NULL, NULL); count++) {
		r = of_address_to_resource(node, count, &base, &length);
		if (r)
			return SETERR(r);
		if (!length || base >= PHY_ADDR_MAX || length > PHY_ADDR_MAX - base)
			return SETERR(EINVAL);
		if(base>UINTPTR_MAX||length>UINTN_MAX||length>UINTPTR_MAX-base)
			return SETERR(EOVERFLOW);
	}
	for (int i = 0; i < count; i++) {
		r = of_address_to_resource(node, i, &base, &length);
		if (r)
			return SETERR(r);
		if (!device_mem_add_locked(dev, base, length))
			return SETERR(errno ?: ENOMEM);
	}
	RET(0);
}
spinlock_lock_func(
	device_fill_of_node_physical, int, (device *dev, of_node *node),
	(dev, node), &dev->lock, dev && dev->driver, SETERR(EINVAL)
)

int device_fill_of_node_with_parent_locked(device*dev,of_node*node,int parent_node){
	if(parent_node<0)RET(EINVAL);
	return device_fill_of_node_locked(dev,node);
}
spinlock_lock_func(
	device_fill_of_node_with_parent,int,
	(device*dev,of_node*node,int parent_node),(dev,node,parent_node),
	&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

static void copy_features(device*dev,const driver*drv){
	dev->features.console=drv->features.console;
	dev->features.logger=drv->features.logger;
}

device*device_create_by_driver(const driver*drv){
	device*dev;
	if(unlikely(!drv))EPRET(EINVAL);
	dev=zalloc(sizeof(device));
	if(unlikely(!dev))ERRDONE(ENOMEM);
	dev->driver=drv;
	dev->status=DEVICE_STOPPED;
	dev->numa_nid=NUMA_NO_NODE;
	spinlock_init(&dev->lock);
	spinlock_init(&dev->tx_lock);
	if(drv->data_size>0){
		dev->data=drv->data_init?
			memdup(drv->data_init,drv->data_size):
			zalloc(drv->data_size);
		if(unlikely(!dev->data))ERRDONE(ENOMEM);
	}
	copy_features(dev,drv);
	errno=0;
	return dev;
	done:
	if(!dev)return NULL;
	device_mem_free_all(dev);
	free(dev);
	return NULL;
}

static int device_register_impl(device*parent,device*dev){
	char name[sizeof(dev->id)];
	int err;
	if(unlikely(!dev||!dev->driver||!dev->id[0]))RET(EINVAL);
	if(unlikely(!parent&&dev!=drv_system))RET(EINVAL);
	if(unlikely(!dev->driver->suspend!=!dev->driver->resume)){
		log_err("%s: driver %s has only one of suspend and resume",dev->id,dev->driver->id);
		RET(EINVAL);
	}
	spinlock_lock(&dev->lock);
	if(unlikely(device_find_by_id_locked(dev->id))){
		if((!device_parent_name(parent,dev,name,sizeof(name))||device_find_by_id_locked(name))&&
		   (!device_path_name(dev,name,sizeof(name))||device_find_by_id_locked(name)))DONE(EEXIST);
		strlcpy(dev->id,name,sizeof(dev->id));
	}
	device_bus_registry_changed();
	if(list_obj_add_new(&drv_devices,dev)!=0)goto done;
	if(parent&&spinlock_with_val(
		&parent->lock,int,
		list_obj_add_new(&parent->children,dev)
	)!=0)goto done;
	dev->parent=parent;
	device_index_add(dev);
	if(dev->numa_nid<0&&parent)dev->numa_nid=parent->numa_nid;
	device_links_add(dev);
	__atomic_store_n(&dev->bus_registered,true,__ATOMIC_RELEASE);
	spinlock_unlock(&dev->lock);
	device_numa_sysfs_register(dev);
	device_bus_event(dev,"add");
	if(parent)__atomic_store_n(&parent->bus_dirty,true,__ATOMIC_RELEASE);
	RET(0);
	done:err=errno?:EIO;
	list_obj_del_data(&drv_devices,dev,NULL);
	if(parent)spinlock_with(
		&parent->lock,
		list_obj_del_data(&parent->children,dev,NULL)
	);
	spinlock_unlock(&dev->lock);
	RET(err);
}

int device_register_locked(device*parent,device*dev){
	int error=device_handoff_mutation_begin();
	if(error)return SETERR(error);
	error=device_register_impl(parent,dev);
	device_handoff_mutation_end();
	return error;
}

spinlock_lock_func(
	device_register,int,(device*parent,device*dev),
	(parent,dev),&devs_lock,dev&&dev->driver,SETERR(EINVAL)
)

static int device_unregister_impl(device*dev){
	device*parent;
	device_status previous_status;
	list_ext*entry;
	bool previous_pending,previous_unregistering;
	int r;
	if(unlikely(!dev||!dev->driver||dev==drv_system))RET(EINVAL);
	spinlock_lock(&devs_lock);
	spinlock_lock(&dev->lock);
	if(dev->children){
		r=EBUSY;
		goto fail_locked;
	}
	if(dev->probe_running||dev->remove_running||dev->status==DEVICE_PROBING||(dev->status==DEVICE_REMOVING&&!dev->unregistering)){
		r=EBUSY;
		goto fail_locked;
	}
	entry=list_lookup_data(drv_devices,dev);
	if(!entry){
		/* A callback failure or a post-callback IOMMU refusal remains
		 * unpublished and retryable. */
		if(dev->unregistering&&(dev->status==DEVICE_FAILED||dev->status==DEVICE_REMOVING)&&dev->parent)
			__atomic_store_n(&dev->status,DEVICE_REMOVING,__ATOMIC_RELEASE);
		else{
			r=ENOENT;
			goto fail_locked;
		}
	}else{
		parent=dev->parent;
		previous_status=dev->status;
		previous_pending=dev->remove_pending;
		previous_unregistering=dev->unregistering;
		dev->remove_pending|=dev->status==DEVICE_STARTED;
		dev->unregistering=true;
		__atomic_store_n(&dev->status,DEVICE_REMOVING,__ATOMIC_RELEASE);
		device_bus_registry_changed();
		if(list_obj_del((list**)&drv_devices,(list*)entry,NULL)!=0){
			dev->status=previous_status;
			dev->remove_pending=previous_pending;
			dev->unregistering=previous_unregistering;
			r=errno?:EIO;
			goto fail_locked;
		}
		if(parent){
			spinlock_lock(&parent->lock);
			(void)list_obj_del_data(&parent->children,dev,NULL);
			__atomic_store_n(&parent->bus_dirty,true,__ATOMIC_RELEASE);
			spinlock_unlock(&parent->lock);
		}
		device_index_remove(dev);
		__atomic_store_n(&dev->bus_registered,false,__ATOMIC_RELEASE);
	}
	spinlock_unlock(&dev->lock);
	spinlock_unlock(&devs_lock);
	device_numa_sysfs_unregister(dev);
	device_bus_remove(dev);
	bool bound=dev->remove_pending;
	r=driver_call_remove_reserved(dev);
	if(entry){
		if(bound&&!r)device_bus_event(dev,"unbind");
		device_bus_event(dev,"remove");
	}
	if(r)return r;
	spinlock_lock(&dev->lock);
	dev->parent=NULL;
	spinlock_unlock(&dev->lock);
	return 0;
	fail_locked:
	spinlock_unlock(&dev->lock);
	spinlock_unlock(&devs_lock);
	return SETERR(r);
}

int device_unregister(device*dev){
	if(!dev||!dev->driver||dev==drv_system)return SETERR(EINVAL);
	int error=device_handoff_mutation_begin();
	if(error)return SETERR(error);
	/* Refuse a suspended device, or the parent of a suspended MFD cell,
	 * before any cell goes away. */
	if(device_links_pm_suspended(dev)||mfd_cells_suspended(dev)){
		device_handoff_mutation_end();
		return SETERR(EBUSY);
	}
	if((error=mfd_remove_begin(dev))!=0){
		device_handoff_mutation_end();
		return SETERR(error);
	}
	error=mfd_remove_devices(dev);
	if(error||(error=device_links_remove_begin(dev))){
		mfd_remove_end(dev);
		device_handoff_mutation_end();
		return SETERR(error);
	}
	error=device_unregister_impl(dev);
	device_links_remove_end(dev);
	if(!error)device_links_del(dev);
	mfd_remove_end(dev);
	device_handoff_mutation_end();
	/* Unregistering removes the driver as well: its serial client is released as on any remove. */
	if(!error)serdev_consumer_unbound(dev);
	return error;
}

bool device_bus_get(device*dev){
	spinlock_lock(&devs_lock);
	bool alive=dev->bus_registered;
	if(alive)__atomic_add_fetch(&dev->bus_users,1,__ATOMIC_RELAXED);
	spinlock_unlock(&devs_lock);
	return alive;
}

void device_bus_put(device*dev){
	__atomic_sub_fetch(&dev->bus_users,1,__ATOMIC_RELEASE);
}

device**device_bus_snapshot(size_t*count){
	device**devices;
	size_t capacity=0,used;
	*count=0;
	for(;;){
		spinlock_lock(&devs_lock);
		capacity=0;
		for(list_ext*l=list_first_ext(drv_devices);l;l=list_next_ext(l))capacity++;
		spinlock_unlock(&devs_lock);
		if(!capacity){errno=0;return NULL;}
		if(capacity>SIZE_MAX/sizeof(*devices))EPRET(EOVERFLOW);
		devices=malloc(capacity*sizeof(*devices));
		if(!devices)return NULL;
		used=0;
		spinlock_lock(&devs_lock);
		list_ext*l=list_first_ext(drv_devices);
		for(;l&&used<capacity;l=list_next_ext(l)){
			device*dev=l->data;
			__atomic_add_fetch(&dev->bus_users,1,__ATOMIC_RELAXED);
			devices[used++]=dev;
		}
		spinlock_unlock(&devs_lock);
		if(!l){*count=used;errno=0;return devices;}
		device_bus_snapshot_put(devices,used);
	}
}

void device_bus_snapshot_put(device**devices,size_t count){
	for(size_t i=0;i<count;i++)device_bus_put(devices[i]);
	free(devices);
}

static device**device_probe_snapshot(size_t*count){
	return device_bus_snapshot(count);
}

static void device_probe_snapshot_put(device**devices,size_t count){
	device_bus_snapshot_put(devices,count);
}

device**device_observation_copy(size_t*count){
	if(!count)EPRET(EINVAL);
	*count=0;
	size_t capacity=0,used=0;
	list_ext*entry;
	spinlock_lock(&devs_lock);
	for(entry=list_first_ext(drv_devices);entry;entry=list_next_ext(entry))capacity++;
	spinlock_unlock(&devs_lock);
	if(!capacity){
		errno=0;
		return NULL;
	}
	if(capacity>SIZE_MAX/sizeof(device*))EPRET(EOVERFLOW);
	device**snapshot=malloc(capacity*sizeof(*snapshot));
	if(!snapshot)return NULL;
	spinlock_lock(&devs_lock);
	for(entry=list_first_ext(drv_devices);entry&&used<capacity;entry=list_next_ext(entry))snapshot[used++]=entry->data;
	bool changed=entry||used!=capacity;
	spinlock_unlock(&devs_lock);
	if(changed){
		free(snapshot);
		EPRET(ESTALE);
	}
	*count=used;
	return snapshot;
}

size_t device_find_all_by_of_node(of_node*node,device**out,size_t capacity){
	size_t count=0;
	if(!of_node_is_valid(node))return 0;
	spinlock_lock(&devs_lock);
	device**slot=of_node_device_slot(node);
	if(slot){
		for(device*dev=*slot;dev;dev=dev->of_hash_next)
			if(dev->driver&&count<capacity)out[count++]=dev;
	}else for(list_ext*l=list_first_ext(drv_devices);l;l=list_next_ext(l)){
		device*dev=l->data;
		if(dev&&dev->driver&&of_node_equal(node,&dev->of)&&count<capacity)out[count++]=dev;
	}
	spinlock_unlock(&devs_lock);
	return count;
}

device*device_find_by_type_locked(driver_type type){
	list_ext*l;
	if((l=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(unlikely(!dev||!dev->driver))continue;
		if(type!=DRIVER_NONE&&type!=dev->driver->type)continue;
		return dev;
	}while((l=list_next_ext(l)));
	return NULL;
}
spinlock_lock_func(
	device_find_by_type,device*,(driver_type type),
	(type),&devs_lock,true,PSETERR(EINVAL)
)

device*device_find_by_id_locked(const char*id){
	if(unlikely(!id||!*id))EPRET(EINVAL);
	unsigned bucket=hash_string(id)%DEVICE_ID_BUCKETS;
	for(device*dev=device_ids[bucket];dev;dev=dev->id_hash_next)
		if(dev->driver&&!strcmp(dev->id,id))return dev;
	EPRET(ENOENT);
}
spinlock_lock_func(
	device_find_by_id,device*,(const char*id),
	(id),&devs_lock,id&&*id,PSETERR(EINVAL)
)

device*device_find_by_driver_id_locked(const char*id){
	list_ext*l;
	if(unlikely(!id||!*id))EPRET(EINVAL);
	if((l=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(unlikely(!dev||!dev->driver))continue;
		if(strcmp(dev->driver->id,id)!=0)continue;
		return dev;
	}while((l=list_next_ext(l)));
	EPRET(ENOENT);
}
spinlock_lock_func(
	device_find_by_driver_id,device*,(const char*id),
	(id),&devs_lock,id&&*id,PSETERR(EINVAL)
)

static device*device_find_node_locked(of_node*node,bool placeholders){
	list_ext*l;
	device*placeholder=NULL;
	if(unlikely(!of_node_is_valid(node)))EPRET(EINVAL);
	device**slot=of_node_device_slot(node);
	if(slot){
		for(device*dev=*slot;dev;dev=dev->of_hash_next){
			if(!dev->driver)continue;
			if(!dev->bus_unmatched)return dev;
			if(placeholders&&!placeholder)placeholder=dev;
		}
		if(placeholder)return placeholder;
		EPRET(ENOENT);
	}
	if((l=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(unlikely(!dev||!dev->driver))continue;
		if(!of_node_equal(node,&dev->of))continue;
		if(!dev->bus_unmatched)return dev;
		if(placeholders&&!placeholder)placeholder=dev;
	}while((l=list_next_ext(l)));
	if(placeholder)return placeholder;
	EPRET(ENOENT);
}

device*device_find_by_node_locked(fdt fdt,int node){
	of_node of={.fdt=&fdt,.node=node};
	return device_find_node_locked(&of,true);
}
spinlock_lock_func(
	device_find_by_node,device*,(fdt fdt,int node),
	(fdt,node),&devs_lock,fdt&&node>=0,PSETERR(EINVAL)
)

device*device_find_by_of_node_locked(of_node*node){
	return device_find_node_locked(node,true);
}
spinlock_lock_func(
	device_find_by_of_node,device*,(of_node*node),
	(node),&devs_lock,node,PSETERR(EINVAL)
)

static device*device_find_owner_by_node_locked(fdt fdt,int node){
	of_node of={.fdt=&fdt,.node=node};
	return device_find_node_locked(&of,false);
}
spinlock_lock_func(
	device_find_owner_by_node,device*,(fdt fdt,int node),
	(fdt,node),&devs_lock,fdt&&node>=0,PSETERR(EINVAL)
)

static device*device_find_owner_by_of_node_locked(of_node*node){
	return device_find_node_locked(node,false);
}
spinlock_lock_func(
	device_find_owner_by_of_node,device*,(of_node*node),
	(node),&devs_lock,node,PSETERR(EINVAL)
)

static bool probe_with_parents(device*dev);

static void probe_suppliers(device*dev,unsigned depth);

/* A provider may register what it provides through a child device of its own without a node, as PSCI does its domains. */
static void probe_provider_children(device*provider,unsigned depth){
	device*pending[8];
	size_t count=0;
	spinlock_lock(&provider->lock);
	for(list_ext*entry=list_first_ext(provider->children);entry&&count<ARRAY_SIZE(pending);entry=list_next_ext(entry)){
		device*child=entry->data;
		if(child&&child->driver&&!of_node_is_valid(&child->of)&&(child->status==DEVICE_STOPPED||child->status==DEVICE_DEFERRED))
			pending[count++]=child;
	}
	spinlock_unlock(&provider->lock);
	for(size_t i=0;i<count;i++){
		probe_suppliers(pending[i],depth+1);
		(void)probe_with_parents(pending[i]);
	}
}

static void probe_supplier_list(device*dev,unsigned depth,const char*list,const char*cells_name,bool clocks_only){
	const fdt32_t*cells;
	int length;
	if(!(cells=of_get_property(&dev->of,list,&length))||length%(int)sizeof(*cells))return;
	for(int index=0;index<length/(int)sizeof(*cells);){
		const fdt32_t*count;
		device*provider;
		of_node node;
		int count_length;
		if(of_find_node_by_phandle(&dev->of,fdt32_to_cpu(cells[index]),&node))return;
		count=of_get_property(&node,cells_name,&count_length);
		if(count&&count_length!=(int)sizeof(*count))return;
		uint32_t arguments=count?fdt32_to_cpu(*count):0;
		if(arguments>length/(int)sizeof(*cells)-index-1)return;
		index+=1+(int)arguments;
		/* A provider sub-node, such as one PSCI domain, belongs to its parent's device. */
		provider=device_find_owner_by_of_node(&node);
		for(int up=0;!provider&&!clocks_only&&up<3&&!of_get_parent(&node,&node);up++)
			provider=device_find_owner_by_of_node(&node);
		if(!provider||provider==dev||!provider->driver)continue;
		if(clocks_only&&provider->driver->type!=DRIVER_CLOCK)continue;
		if(provider->status==DEVICE_STARTED&&!clocks_only)probe_provider_children(provider,depth);
		if(provider->status!=DEVICE_STOPPED&&provider->status!=DEVICE_DEFERRED)continue;
		probe_suppliers(provider,depth+1);
		(void)probe_with_parents(provider);
	}
}

/*
 * Bring up the clock controllers and power domain providers a device uses
 * before it, as Linux's device links order suppliers. Otherwise a consumer
 * early in the tree probes against a clock tree whose root is not there yet
 * and defers. Other clock providers, such as PHYs, keep the tree order.
 */
static void probe_suppliers(device*dev,unsigned depth){
	if(depth>4)return;
	probe_supplier_list(dev,depth,"clocks","#clock-cells",true);
	probe_supplier_list(dev,depth,"power-domains","#power-domain-cells",false);
}

static bool probe_one(device*dev){
	uint64_t start;
	int r;
	if(dev->bus_unbound)return false;
	switch(dev->status){
		case DEVICE_STOPPED:
		case DEVICE_DEFERRED:break;
		default:return false;
	}
	log_verbose("probe attempt %s (%s)",dev->id,dev->driver->id);
	probe_suppliers(dev,0);
	start=timer_is_initialized()?timer_read_milliseconds():0;
	r=driver_call_probe(dev);
	if(start&&timer_read_milliseconds()-start>=100U)
		log_debug("probe of %s (%s) took %llu ms",dev->id,dev->driver->id,(unsigned long long)(timer_read_milliseconds()-start));
	/* driver_call_probe() has said why it failed. */
	if(r!=0){
		if(r==EPROBE_DEFER)
			log_verbose("probe deferred %s (%s): %s",dev->id,dev->driver->id,strerror(r));
		return false;
	}
	log_verbose("probe complete %s (%s)",dev->id,dev->driver->id);
	if(dev->driver->type==DRIVER_SERIAL){
		/* not the early boot console: replay what was logged before it came up, as Linux */
		if(boot_serial_console_selected(dev)&&!dev->features.early)
			serial_logger_register_replay_locked(dev,LOG_ALL);
		else if(boot_serial_console_selected(dev))
			serial_logger_register_locked(dev,LOG_ALL);
	}
	return true;
}

static const char*device_status_name(device*dev){
	device_status status=dev->status;
	/* ENODEV means the hardware is not fitted, which is not a probe failure. */
	if(dev->absent)return "absent";
	switch(status){
		case DEVICE_NONE:return "none";
		case DEVICE_STOPPED:return "stopped";
		case DEVICE_PROBING:return "probing";
		case DEVICE_STARTED:return "started";
		case DEVICE_REMOVING:return "removing";
		case DEVICE_FAILED:return "failed";
		case DEVICE_DEFERRED:return "deferred";
		default:return "unknown";
	}
}

size_t device_probe_status_text(device*dev,char*value,size_t size){
	int used;
	if(!dev||!value||!size)return 0;
	if(dev->probe_errno)
		used=snprintf(value,size,"%s at %s: %s (errno %d)",device_status_name(dev),
			dev->probe_step?:"probe",strerror(dev->probe_errno),dev->probe_errno);
	else used=snprintf(value,size,"%s",device_status_name(dev));
	return used>0&&(size_t)used<size?(size_t)used:0;
}

static bool device_absent_below(device*dev){
	for(;dev;dev=dev->parent)if(dev->absent)return true;
	return false;
}

static void device_report_not_started(void){
	device**devices;
	size_t total;
	devices=device_probe_snapshot(&total);
	for(size_t i=0;i<total;i++){
		device*dev=devices[i];
		char summary[256];
		if(dev&&dev->status==DEVICE_STARTED&&dev->domains_deferred)
			dev_warn(dev,"power domains never registered, firmware state was kept");
		if(dev&&dev->status==DEVICE_STARTED&&dev->clocks_deferred)
			dev_debug(dev,"clock defaults still deferred, firmware state was kept");
		if(!dev||!dev->driver||dev->bus_unbound||dev->status==DEVICE_STARTED)continue;
		/* Hardware not fitted, and what hangs below it, was said when its probe found that. */
		if(device_absent_below(dev))continue;
		if(!device_probe_status_text(dev,summary,sizeof(summary)))continue;
		log_info("not started %s (%s): %s",dev->id,dev->driver->id,summary);
	}
	device_probe_snapshot_put(devices,total);
}

/*
 * An early device took the firmware's state before its domain providers
 * existed; attach it once a pass has brought them. A removal racing with
 * this has already detached, so a device no longer started gives the
 * attachment back.
 */
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
static device*attach_hold_dev;
static completion*attach_hold_entered,*attach_hold_release;

void device_test_attach_hold(device*dev,completion*entered,completion*release){
	attach_hold_entered=entered;
	attach_hold_release=release;
	__atomic_store_n(&attach_hold_dev,dev,__ATOMIC_RELEASE);
}
#endif

/*
 * The attach runs as a lifecycle mutation: a suspend pass, which observes
 * the device set, cannot start between the suspended check and the attach.
 * Refused, it waits for the pass the next observation end kicks.
 */
static void attach_deferred_domains(device**devices,size_t total){
	for(size_t i=0;i<total;i++){
		device*dev=devices[i];
		bool started;
		int r;
		if(!dev||!dev->domains_deferred||dev->status!=DEVICE_STARTED)continue;
		if(device_handoff_mutation_begin())continue;
		if(device_links_pm_suspended(dev)){
			device_handoff_mutation_end();
			continue;
		}
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
		if(__atomic_load_n(&attach_hold_dev,__ATOMIC_ACQUIRE)==dev){
			__atomic_store_n(&attach_hold_dev,NULL,__ATOMIC_RELEASE);
			complete(attach_hold_entered);
			while(wait_for_completion(attach_hold_release))task_yield();
		}
#endif
		if((r=power_domain_attach_all(dev))==EPROBE_DEFER){
			device_handoff_mutation_end();
			continue;
		}
		spinlock_lock(&dev->lock);
		started=dev->status==DEVICE_STARTED;
		dev->domains_deferred=false;
		spinlock_unlock(&dev->lock);
		device_handoff_mutation_end();
		if(r)dev_warn(dev,"attach power domains failed: %s",strerror(r));
		else if(!started)(void)power_domain_detach_all(dev);
		else dev_debug(dev,"power domains attached");
	}
}

static size_t retry_deferred_buses(void){
	size_t bound=0;
	FOREACH_INITDATA(INITDATA_DEFERRED_RETRY,item){
		device_deferred_retry retry=(device_deferred_retry)item.data->value;
		if(retry)bound+=retry();
	}
	return bound;
}

/* A child stopped because its parent's probe failed, now that the parent runs. */
static bool waits_on_started_parent(device*dev){
	bool waits;
	if(!dev->parent)return false;
	spinlock_lock(&dev->parent->lock);
	waits=dev->parent_failed&&dev->parent->status==DEVICE_STARTED;
	spinlock_unlock(&dev->parent->lock);
	return waits;
}

/* One convergence pass over devices that were stopped or deferred. A pass
 * repeats while some device actually started, so a supplier brought up by
 * this pass can unblock a consumer in the next one. */
static size_t probe_pass(bool include_stopped,size_t*started){
	device**devices=NULL;
	size_t total=0;
	size_t cnt=0;
	size_t bound;
	bool cont=false;
	do{
		cont=false;
		device_probe_snapshot_put(devices,total);
		devices=device_probe_snapshot(&total);
		for(size_t i=0;i<total;i++){
			device*dev=devices[i];
			if(unlikely(!dev||!dev->driver))continue;
			if(dev->status!=DEVICE_DEFERRED&&
				!(dev->status==DEVICE_STOPPED&&(include_stopped||waits_on_started_parent(dev))))continue;
			if(probe_one(dev))cont=true,cnt++;
		}
		attach_deferred_domains(devices,total);
		for(size_t i=0;i<total;i++){
			device*dev=devices[i];
			if(!dev||!dev->clocks_deferred)continue;
			int r=driver_retry_clock_defaults(dev);
			if(r&&r!=EPROBE_DEFER&&r!=EBUSY)
				dev_warn(dev,"deferred clock defaults failed: %s",strerror(r));
		}
		/* Bus clients deferred on what this pass brought up (storage, suppliers). */
		if((bound=retry_deferred_buses()))cont=true,cnt+=bound;
	}while(cont);
	device_probe_snapshot_put(devices,total);
	*started=cnt;
	return cnt;
}

size_t device_probe_all_locked(void){
	size_t cnt=0;
	log_verbose("starting all devices");
	probe_pass(true,&cnt);
	log_info("started %zu devices",cnt);
	device_report_not_started();
	return cnt;
}

/* A condition that is not a device (a CPU reaching its scheduler, a
 * clocksource, an IRQ domain) can become ready after every device probe
 * pass has finished. Nothing in the boot sequence would retry the devices
 * that deferred on it, so re-run the deferred list from a work item once
 * such an event happens. Queuing is idempotent: one pending pass covers
 * every trigger that arrived while it had not run yet, and a trigger that
 * arrives while it runs queues exactly one more pass. */
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
static unsigned deferred_passes;

unsigned device_test_deferred_passes(void){
	return __atomic_load_n(&deferred_passes,__ATOMIC_ACQUIRE);
}
#endif

static void deferred_probe_workfn(work_struct*work){
	size_t cnt=0;
	(void)work;
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
	__atomic_add_fetch(&deferred_passes,1,__ATOMIC_RELEASE);
#endif
	probe_pass(false,&cnt);
	if(cnt)log_verbose("deferred probe retry started %zu devices",cnt);
}
static DECLARE_WORK(deferred_probe_work,deferred_probe_workfn);

void device_schedule_deferred_probe(void){
	schedule_work(&deferred_probe_work);
}

void device_flush_deferred_probe(void){
	flush_work(&deferred_probe_work);
}

static bool probe_with_parents(device*dev){
	if(unlikely(!dev||!dev->driver))return false;
	if(dev->bus_unbound)return false;
	if(dev->status==DEVICE_STARTED)return true;
	if(dev->parent&&dev->parent!=drv_system&&dev->parent->status!=DEVICE_STARTED&&!probe_with_parents(dev->parent))return false;
	return driver_call_probe(dev)==0;
}

size_t device_probe_type_locked(driver_type type){
	device**devices;
	size_t total;
	size_t cnt=0;
	if(type==DRIVER_NONE)return 0;
	devices=device_probe_snapshot(&total);
	/* An interrupt controller commonly sits below /soc or /scb. Bring its
	 * device-tree parent chain up first so an early type probe does not depend
	 * on the later all-device traversal having visited those buses already. */
	for(size_t i=0;i<total;i++){
		device*dev=devices[i];
		if(!dev||!dev->driver||dev->driver->type!=type||dev->status==DEVICE_STARTED)continue;
		if(probe_with_parents(dev))cnt++;
	}
	device_probe_snapshot_put(devices,total);
	return cnt;
}

/* As with device_probe_all(), callbacks must run without devs_lock held:
 * provider lookups performed by a probe take that registry lock themselves. */
size_t device_probe_type(driver_type type){
	if(type==DRIVER_NONE){
		errno=EINVAL;
		return 0;
	}
	errno=0;
	return device_probe_type_locked(type);
}
/*
 * Deliberately does not hold devs_lock across the probe callbacks.
 *
 * A probe legitimately looks other devices up: a clock, regulator, GPIO or
 * pinctrl consumer resolves its provider phandle through
 * device_find_by_node(), which takes devs_lock itself. Holding the registry
 * lock here would self-deadlock the first driver that has a provider
 * dependency, and the spinlocks are not recursive.
 *
 * The traversal uses a pointer snapshot. Unregister removes list nodes but
 * deliberately retains device allocations, so callbacks can run without
 * devs_lock and without invalidating the snapshot.
 */
size_t device_probe_all(void){
	return device_probe_all_locked();
}

static bool device_descends_from(device*dev,device*root){
	for(dev=dev?dev->parent:NULL;dev;dev=dev->parent)
		if(dev==root)return true;
	return false;
}

/* Probe the children held on a parent that failed and has now started. */
size_t device_probe_held_children(device*parent){
	device**devices;
	size_t total=0,cnt=0;
	if(!parent)return 0;
	devices=device_probe_snapshot(&total);
	for(size_t i=0;i<total;i++){
		device*dev=devices[i];
		bool held;
		if(!dev||!dev->driver||dev->parent!=parent)continue;
		spinlock_lock(&parent->lock);
		held=dev->parent_failed;
		spinlock_unlock(&parent->lock);
		if(!held||dev->status!=DEVICE_STOPPED)continue;
		if(probe_one(dev))cnt++;
	}
	device_probe_snapshot_put(devices,total);
	return cnt;
}

/* Probe devices created below a running parent after the boot pass ended. */
size_t device_probe_subtree(device*root){
	device**devices=NULL;
	size_t total=0,cnt=0;
	bool cont;
	if(!root)return 0;
	do{
		cont=false;
		device_probe_snapshot_put(devices,total);
		devices=device_probe_snapshot(&total);
		for(size_t i=0;i<total;i++){
			device*dev=devices[i];
			if(!dev||!dev->driver||dev==root||!device_descends_from(dev,root))continue;
			if(dev->status!=DEVICE_STOPPED&&dev->status!=DEVICE_DEFERRED)continue;
			if(probe_one(dev))cont=true,cnt++;
		}
	}while(cont);
	device_probe_snapshot_put(devices,total);
	return cnt;
}

/*
 * One pass over parent's direct children that deferred, of drv when it is
 * given: each is probed once. A supplier that just became available calls
 * this; unlike device_probe_subtree() it never probes a device someone has
 * only just registered, and never loops.
 */
size_t device_probe_deferred_children(device*parent,const driver*drv,size_t*probing){
	size_t total=0,cnt=0,busy=0;
	if(!parent)return 0;
	device**devices=device_probe_snapshot(&total);
	for(size_t i=0;i<total;i++){
		device*dev=devices[i];
		if(!dev||!dev->driver||dev->parent!=parent)continue;
		if(drv&&dev->driver!=drv)continue;
		/* One still probing may defer after this pass: the caller learns of it and may look again. */
		if(dev->status==DEVICE_PROBING||__atomic_load_n(&dev->probe_running,__ATOMIC_ACQUIRE)){busy++;continue;}
		if(dev->status!=DEVICE_DEFERRED)continue;
		unsigned attempts=__atomic_load_n(&dev->probe_attempts,__ATOMIC_ACQUIRE);
		if(probe_one(dev))cnt++;
		/*
		 * A probe that was not even admitted, a device observer having held
		 * the lifecycle for a moment, leaves it deferred untried: it counts
		 * as still to look at, not as done.
		 */
		else if(dev->status==DEVICE_DEFERRED&&__atomic_load_n(&dev->probe_attempts,__ATOMIC_ACQUIRE)==attempts)busy++;
	}
	device_probe_snapshot_put(devices,total);
	if(probing)*probing=busy;
	return cnt;
}

fdt device_get_fdt_locked(device*dev){
	return of_node_get_fdt(&dev->of);
}
spinlock_lock_func(
	device_get_fdt,fdt,(device*dev),
	(dev),&dev->lock,dev,PSETERR(EINVAL)
)

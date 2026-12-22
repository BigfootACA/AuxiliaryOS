/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"endpoint-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

static spinlock inventory_lock=spinlock_initiator;
static display_endpoint*endpoints;
static uint64_t next_id=1,next_attachment=1,inventory_generation;

static device*display_of_device(device*dev){
	for(;dev;dev=dev->parent)if(of_node_get_fdt(&dev->of))return dev;
	return NULL;
}

static void display_copy_path(char*destination,size_t size,device*dev){
	if(!dev)return;
	char*path=of_get_path(&dev->of,NULL);
	if(!path)return;
	size_t length=strlen(path);
	if(length<size)memcpy(destination,path,length+1);
	free(path);
}

static void display_copy_bus(display_record*record,device*dev){
	device*physical=display_of_device(dev);
	device*bus=physical?display_of_device(physical->parent):NULL;
	display_copy_path(record->physical_path,sizeof(record->physical_path),physical);
	display_copy_path(record->bus_path,sizeof(record->bus_path),bus);
	device*resource=dev;
	while(resource&&!resource->res)resource=resource->parent;
	if(resource&&resource->res){
		record->bus_address=resource->res->real?resource->res->real:resource->res->base;
		record->bus_length=resource->res->length;
	}
}

static void notify_inventory(uint64_t generation){
	FOREACH_INITDATA(INITDATA_DISPLAY_OBSERVER,item){
		display_inventory_observer observer=(display_inventory_observer)item.data->value;
		if(observer)observer(generation);
	}
}

display_endpoint*display_endpoint_ref(display_endpoint*endpoint){
	if(!endpoint)return NULL;
	unsigned count=__atomic_load_n(&endpoint->references,__ATOMIC_RELAXED);
	do{
		if(!count||count==UINT_MAX)return NULL;
	}while(!__atomic_compare_exchange_n(&endpoint->references,&count,count+1,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED));
	return endpoint;
}

void display_endpoint_put(display_endpoint*endpoint){
	if(!endpoint||__atomic_fetch_sub(&endpoint->references,1,__ATOMIC_ACQ_REL)!=1)return;
	free(endpoint->modes);
	display_edid_blob_put(endpoint->edid);
	display_edid_blob_put(endpoint->edid_override);
	free(endpoint);
}

display_endpoint*display_endpoint_prepare(device*dev,const display_mode*modes,size_t count,size_t current){
	if(!dev||!dev->driver||!modes||!count||current>=count||count>SIZE_MAX/sizeof(*modes))EPRET(EINVAL);
	display_endpoint*endpoint=zalloc(sizeof(*endpoint));
	if(!endpoint)return NULL;
	if(!(endpoint->modes=malloc(count*sizeof(*modes)))){
		free(endpoint);
		return NULL;
	}
	memcpy(endpoint->modes,modes,count*sizeof(*modes));
	endpoint->references=1;
	endpoint->backing=dev;
	endpoint->record.mode_count=count;
	endpoint->record.current_mode=current;
	endpoint->record.output_generation=1;
	spinlock_init(&endpoint->metadata_lock);
	mutex_init(&endpoint->access_lock,"display-endpoint");
	strlcpy(endpoint->record.device_id,dev->id,sizeof(endpoint->record.device_id));
	strlcpy(endpoint->record.driver_id,dev->driver->id,sizeof(endpoint->record.driver_id));
	strlcpy(endpoint->record.name,dev->driver->name,sizeof(endpoint->record.name));
	display_copy_bus(&endpoint->record,dev);
	if(endpoint->record.physical_path[0]){
		int written=snprintf(endpoint->record.connector_key,
			sizeof(endpoint->record.connector_key),"of:%s",endpoint->record.physical_path);
		if(written<0||(size_t)written>=sizeof(endpoint->record.connector_key))
			endpoint->record.connector_key[0]=0;
	}
	if(dev->data){
		display_device*display=dev->data;
		if(display->connector_key[0])strlcpy(endpoint->record.connector_key,
			display->connector_key,sizeof(endpoint->record.connector_key));
		endpoint->record.role=(display_endpoint_role)display->endpoint_role;
		endpoint->record.scanout=(display_endpoint_scanout)display->endpoint_scanout;
	}
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	if(next_id)endpoint->record.id=next_id++;
	if(next_attachment)endpoint->record.attachment=next_attachment++;
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	if(!endpoint->record.id){
		display_endpoint_put(endpoint);
		EPRET(EOVERFLOW);
	}
	return endpoint;
}

void display_endpoint_publish(display_device*display){
	display_endpoint*endpoint=display->endpoint;
	if(!endpoint)return;
	uint64_t generation=0;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	spinlock_lock(&endpoint->metadata_lock);
	if(!endpoint->published){
		if(inventory_generation!=UINT64_MAX)inventory_generation++;
		endpoint->record.generation=inventory_generation;
		endpoint->record.connected=true;
		endpoint->invalidated=false;
		endpoint->record.current_mode=display->current_mode;
		endpoint->record.mode_generation=display->screen.generation;
		endpoint->next=endpoints;
		endpoints=endpoint;
		endpoint->published=true;
		generation=inventory_generation;
	}
	spinlock_unlock(&endpoint->metadata_lock);
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	if(generation)notify_inventory(generation);
}

int display_device_set_identity(
	display_device*display,const char*connector_key,
	display_endpoint_role role,display_endpoint_scanout scanout
){
	if(!display)return EINVAL;
	if(connector_key){
		if(strnlen(connector_key,DISPLAY_RECORD_CONNECTOR_KEY_MAX)>=
			DISPLAY_RECORD_CONNECTOR_KEY_MAX)return ENAMETOOLONG;
		strlcpy(display->connector_key,connector_key,sizeof(display->connector_key));
	}else display->connector_key[0]=0;
	display->endpoint_role=(unsigned)role;
	display->endpoint_scanout=(unsigned)scanout;
	return 0;
}

int display_endpoint_invalidate(display_endpoint*endpoint){
	uint64_t generation=0;
	device*backing;
	if(!endpoint)return EINVAL;
	mutex_lock_uninterruptible(&endpoint->access_lock);
	if(endpoint->invalidated){
		mutex_unlock(&endpoint->access_lock);
		return 0;
	}
	endpoint->invalidated=true;
	endpoint->suspended=true;
	backing=endpoint->backing;
	/* Retained metadata may outlive the hardware; never hand out a stale device. */
	endpoint->backing=NULL;
	(void)display_surfaces_detach(endpoint);
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	spinlock_lock(&endpoint->metadata_lock);
	endpoint->record.connected=false;
	if(endpoint->record.output_generation!=UINT64_MAX)endpoint->record.output_generation++;
	if(endpoint->published){
		display_endpoint**at;
		for(at=&endpoints;*at&&*at!=endpoint;at=&(*at)->next);
		if(*at)*at=endpoint->next;
		endpoint->next=NULL;
		endpoint->published=false;
		if(inventory_generation!=UINT64_MAX)inventory_generation++;
		endpoint->record.generation=inventory_generation;
		generation=inventory_generation;
	}
	spinlock_unlock(&endpoint->metadata_lock);
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	mutex_unlock(&endpoint->access_lock);
	if(generation)notify_inventory(generation);
	if(backing)display_notify(backing,DISPLAY_NOTIFY_ENDPOINT_REVOKED);
	return 0;
}

void display_endpoint_detach(display_device*display){
	display_endpoint*endpoint=display->endpoint;
	if(!endpoint)return;
	mutex_lock_uninterruptible(&endpoint->access_lock);
	endpoint->backing=NULL;
	endpoint->suspended=true;
	endpoint->invalidated=true;
	uint64_t generation=0;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	spinlock_lock(&endpoint->metadata_lock);
	display->endpoint=NULL;
	endpoint->record.connected=false;
	if(endpoint->record.output_generation!=UINT64_MAX)endpoint->record.output_generation++;
	if(endpoint->published){
		display_endpoint**at;
		for(at=&endpoints;*at&&*at!=endpoint;at=&(*at)->next);
		if(*at)*at=endpoint->next;
		endpoint->next=NULL;
		endpoint->published=false;
		if(inventory_generation!=UINT64_MAX)inventory_generation++;
		endpoint->record.generation=inventory_generation;
		generation=inventory_generation;
	}
	spinlock_unlock(&endpoint->metadata_lock);
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	mutex_unlock(&endpoint->access_lock);
	if(generation)notify_inventory(generation);
	display_endpoint_put(endpoint);
}

void display_endpoint_mode_changed(display_device*display,size_t index,uint64_t mode_generation){
	uint64_t generation=0;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	display_endpoint*endpoint=display->endpoint;
	if(endpoint&&!endpoint->invalidated){
		spinlock_lock(&endpoint->metadata_lock);
		if(index<endpoint->record.mode_count&&endpoint->record.mode_generation<mode_generation){
			if(endpoint->record.output_generation!=UINT64_MAX)endpoint->record.output_generation++;
			/* The attachment stays: it names the registration, not the mode. */
			endpoint->record.current_mode=index;
			endpoint->record.mode_generation=mode_generation;
			if(endpoint->published){
				if(inventory_generation!=UINT64_MAX)inventory_generation++;
				endpoint->record.generation=inventory_generation;
				generation=inventory_generation;
			}
		}
		spinlock_unlock(&endpoint->metadata_lock);
	}
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	if(generation)notify_inventory(generation);
}

uint64_t display_inventory_generation(void){
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	uint64_t generation=inventory_generation;
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	return generation;
}

void display_endpoint_metadata_changed(display_endpoint*endpoint){
	uint64_t generation=0;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	spinlock_lock(&endpoint->metadata_lock);
	if(endpoint->published){
		if(inventory_generation!=UINT64_MAX)inventory_generation++;
		endpoint->record.generation=inventory_generation;
		generation=inventory_generation;
	}
	spinlock_unlock(&endpoint->metadata_lock);
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	if(generation)notify_inventory(generation);
}

int display_inventory_snapshot(display_record*records,size_t capacity,size_t*written,size_t*total){
	if(!written||!total||(!records&&capacity))return EINVAL;
	size_t used=0,count=0;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	for(display_endpoint*endpoint=endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->metadata_lock);
		if(used<capacity)records[used++]=endpoint->record;
		count++;
		spinlock_unlock(&endpoint->metadata_lock);
	}
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	*written=used;
	*total=count;
	return count>capacity?ENOSPC:0;
}

display_endpoint*display_endpoint_get_by_id(uint64_t id){
	display_endpoint*result=NULL;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	for(display_endpoint*endpoint=endpoints;endpoint;endpoint=endpoint->next)if(endpoint->record.id==id){
		result=display_endpoint_ref(endpoint);
		break;
	}
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	return result;
}

int display_endpoint_record_get(display_endpoint*endpoint,display_record*record){
	if(!endpoint||!record)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&endpoint->metadata_lock);
	*record=endpoint->record;
	spinlock_unlock_irqrestore(&endpoint->metadata_lock,flags);
	return 0;
}

int display_endpoint_mode_get(display_endpoint*endpoint,size_t index,display_mode*mode){
	if(!endpoint||!mode)return EINVAL;
	if(index>=endpoint->record.mode_count)return ERANGE;
	*mode=endpoint->modes[index];
	return 0;
}

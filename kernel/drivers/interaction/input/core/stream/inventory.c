/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-stream-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

static spinlock inventory_lock=spinlock_initiator;
static input_endpoint*endpoints;
static uint64_t next_id=1,inventory_generation;

static void notify_inventory(uint64_t generation){
	FOREACH_INITDATA(INITDATA_INPUT_OBSERVER,item){
		input_inventory_observer observer=(input_inventory_observer)item.data->value;
		if(observer)observer(generation);
	}
}

input_endpoint*input_endpoint_ref(input_endpoint*endpoint){
	if(!endpoint)return NULL;
	unsigned count=__atomic_load_n(&endpoint->references,__ATOMIC_RELAXED);
	do{
		if(!count||count==UINT_MAX)return NULL;
	}while(!__atomic_compare_exchange_n(&endpoint->references,&count,count+1,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED));
	return endpoint;
}

void input_endpoint_put(input_endpoint*endpoint){
	if(endpoint&&__atomic_fetch_sub(&endpoint->references,1,__ATOMIC_ACQ_REL)==1)free(endpoint);
}

input_dev*input_endpoint_device(input_endpoint*endpoint){
	input_dev*dev;
	uintn_t flags;
	if(!endpoint)return NULL;
	flags=spinlock_lock_irqsave(&inventory_lock);
	dev=endpoint->backing;
	if(dev&&input_device_get(dev))dev=NULL;
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	return dev;
}

bool input_endpoint_is_device(input_endpoint*endpoint,input_dev*dev){
	bool match;
	uintn_t flags;
	if(!endpoint||!dev)return false;
	flags=spinlock_lock_irqsave(&inventory_lock);
	match=endpoint->backing==dev;
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	return match;
}

input_endpoint*input_stream_prepare(void){
	input_endpoint*endpoint=zalloc(sizeof(*endpoint));
	if(!endpoint)return NULL;
	spinlock_init(&endpoint->lock);
	/* Device publication owns one reference; registration retains one across callbacks. */
	endpoint->references=2;
	return endpoint;
}

void input_stream_bind_locked(input_dev*dev,input_endpoint*endpoint){
	input_record*record=&endpoint->record;
	input_stream_state*state=&endpoint->state;
	endpoint->backing=dev;
	dev->endpoint=endpoint;
	strlcpy(record->name,dev->name?:"",sizeof(record->name));
	strlcpy(record->phys,dev->phys?:"",sizeof(record->phys));
	strlcpy(record->uniq,dev->uniq?:"",sizeof(record->uniq));
	record->identity=dev->id;
	record->kind=dev->kind;
	record->ime_roles=dev->detached?0:dev->ime_roles;
	record->properties=dev->properties;
	memcpy(record->evbit,dev->evbit,sizeof(record->evbit));
	memcpy(record->keybit,dev->keybit,sizeof(record->keybit));
	memcpy(record->relbit,dev->relbit,sizeof(record->relbit));
	memcpy(record->absbit,dev->absbit,sizeof(record->absbit));
	memcpy(record->ledbit,dev->ledbit,sizeof(record->ledbit));
	memcpy(record->absinfo,dev->absinfo,sizeof(record->absinfo));
	record->mt_slot_count=dev->mt_slot_count;
	record->connected=true;
	memcpy(state->keys,dev->keystate,sizeof(state->keys));
	memcpy(state->leds,dev->ledstate,sizeof(state->leds));
	for(unsigned axis=0;axis<=ABS_MAX;axis++)state->absolute[axis]=dev->absinfo[axis].value;
	state->mt_slot_count=dev->mt_slot_count;
	state->mt_slot=dev->mt_slot;
	memcpy(state->mt_tracking_id,dev->mt_tracking_id,sizeof(state->mt_tracking_id));
	memcpy(state->mt_values,dev->mt_values,sizeof(state->mt_values));
	state->sequence=dev->event_sequence;
}

int input_stream_register(input_endpoint*endpoint){
	int r=0;
	uint64_t generation=0;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->detached||endpoint->state.disconnected)r=ENODEV;
	else if(!next_id||inventory_generation==UINT64_MAX)r=EOVERFLOW;
	else{
		endpoint->record.id=next_id++;
		endpoint->record.generation=++inventory_generation;
		endpoint->next=endpoints;
		endpoints=endpoint;
		endpoint->published=true;
		generation=inventory_generation;
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	if(generation)notify_inventory(generation);
	return r;
}

void input_stream_unregister(input_endpoint*endpoint){
	uint64_t generation=0;
	if(!endpoint)return;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	spinlock_lock(&endpoint->lock);
	endpoint->backing=NULL;
	endpoint->detached=true;
	if(endpoint->published){
		input_endpoint**at;
		for(at=&endpoints;*at&&*at!=endpoint;at=&(*at)->next);
		if(*at)*at=endpoint->next;
		endpoint->next=NULL;
		endpoint->published=false;
		if(inventory_generation!=UINT64_MAX)inventory_generation++;
		endpoint->record.generation=inventory_generation;
		generation=inventory_generation;
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	if(generation)notify_inventory(generation);
	input_endpoint_put(endpoint);
}

void input_stream_set_attached(input_dev*dev,bool attached){
	input_endpoint*endpoint;
	uintn_t flags;
	if(!dev||(endpoint=dev->endpoint)==NULL)return;
	flags=spinlock_lock_irqsave(&endpoint->lock);
	if(endpoint->backing==dev&&endpoint->record.connected)
		endpoint->record.ime_roles=attached?dev->ime_roles:0;
	spinlock_unlock_irqrestore(&endpoint->lock,flags);
}

uint64_t input_inventory_generation(void){
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	uint64_t generation=inventory_generation;
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	return generation;
}

int input_inventory_snapshot(input_record*records,size_t capacity,size_t*written,size_t*total){
	size_t count=0,used=0;
	if(!written||!total||(!records&&capacity))return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	for(input_endpoint*endpoint=endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(endpoint->record.connected){
			if(used<capacity)
				records[used++]=endpoint->record;
			count++;
		}
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	*written=used;
	*total=count;
	return count>capacity?ENOSPC:0;
}

input_endpoint*input_endpoint_get_by_id(uint64_t id){
	input_endpoint*found=NULL;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	for(input_endpoint*endpoint=endpoints;endpoint;endpoint=endpoint->next){
		if(endpoint->record.id!=id)continue;
		spinlock_lock(&endpoint->lock);
		if(endpoint->record.connected)found=input_endpoint_ref(endpoint);
		spinlock_unlock(&endpoint->lock);
		break;
	}
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	return found;
}

int input_endpoint_record_get(input_endpoint*endpoint,input_record*record){
	if(!endpoint||!record)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&endpoint->lock);
	*record=endpoint->record;
	spinlock_unlock_irqrestore(&endpoint->lock,flags);
	return 0;
}

int input_endpoint_state_get(input_endpoint*endpoint,input_stream_state*state){
	if(!endpoint||!state)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&endpoint->lock);
	*state=endpoint->state;
	spinlock_unlock_irqrestore(&endpoint->lock,flags);
	return 0;
}

int input_endpoint_output(input_endpoint*endpoint,unsigned type,unsigned code,int value){
	input_dev*dev;
	int r;
	if(!endpoint)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&inventory_lock);
	dev=endpoint->backing;
	if(!dev)r=ENODEV;
	else r=input_device_get(dev);
	spinlock_unlock_irqrestore(&inventory_lock,flags);
	if(r)return r;
	r=input_output_event(dev,type,code,value);
	input_device_put(dev);
	return r;
}

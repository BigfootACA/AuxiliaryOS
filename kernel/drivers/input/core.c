/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic input device and event core
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/spinlock.h>
#include<kernel/timer.h>
#include<kernel/input.h>

static input_dev*input_devices;
static input_handler*input_handlers;
static spinlock input_lock=spinlock_initiator;

static bool handler_matches(input_handler*handler,input_dev*dev){
	return !handler->match||handler->match(dev,handler->data);
}

static uint64_t*capability_bitmap(input_dev*dev,unsigned type,
	unsigned code,unsigned*maximum){
	if(!dev||!maximum)return NULL;
	switch(type){
		case EV_SYN:*maximum=EV_MAX;return dev->evbit;
		case EV_KEY:*maximum=KEY_MAX;return dev->keybit;
		case EV_REL:*maximum=REL_MAX;return dev->relbit;
		case EV_ABS:*maximum=ABS_MAX;return dev->absbit;
		case EV_SW:*maximum=SW_MAX;return dev->swbit;
		case EV_MSC:*maximum=MSC_MAX;return dev->mscbit;
		case EV_LED:*maximum=LED_MAX;return dev->ledbit;
		default:(void)code;return NULL;
	}
}

int input_set_capability(input_dev*dev,unsigned type,unsigned code){
	unsigned maximum;
	uint64_t*bitmap=capability_bitmap(dev,type,code,&maximum);
	if(unlikely(!bitmap||code>maximum||type>EV_MAX))RET(EINVAL);
	bitmap[code/64U]|=BIT(code%64U);
	dev->evbit[type/64U]|=BIT(type%64U);
	return 0;
}

bool input_test_capability(input_dev*dev,unsigned type,unsigned code){
	unsigned maximum;
	uint64_t*bitmap=capability_bitmap(dev,type,code,&maximum);
	return bitmap&&code<=maximum&&!!(bitmap[code/64U]&BIT(code%64U));
}

int input_set_abs_params(input_dev*dev,unsigned code,int minimum,int maximum,
	int fuzz,int flat,int resolution){
	input_absinfo*info;
	int r;
	if(unlikely(!dev||code>ABS_MAX||minimum>maximum||fuzz<0||flat<0||
		resolution<0))RET(EINVAL);
	if(unlikely((r=input_set_capability(dev,EV_ABS,code))!=0))return r;
	info=&dev->absinfo[code];
	info->minimum=minimum,info->maximum=maximum,info->fuzz=fuzz;
	info->flat=flat,info->resolution=resolution;
	return 0;
}

int input_register_device(input_dev*dev){
	input_dev*it;
	input_handler*handler;
	input_event_data*events;
	if(unlikely(!dev||!dev->name||!dev->name[0]))RET(EINVAL);
	if(unlikely(!(events=zalloc(sizeof(*events)*INPUT_EVENT_QUEUE_LEN))))RET(ENOMEM);
	spinlock_lock(&input_lock);
	for(it=input_devices;it;it=it->next)if(it==dev)break;
	if(it||dev->registered){
		spinlock_unlock(&input_lock);
		free(events);
		RET(EEXIST);
	}
	spinlock_init(&dev->event_lock);
	dev->events=events;
	dev->event_head=dev->event_count=0;
	dev->event_sequence=dev->dropped_events=0;
	dev->evbit[EV_SYN/64U]|=BIT(EV_SYN%64U);
	spinlock_lock(&dev->event_lock);
	dev->registered=true;
	spinlock_unlock(&dev->event_lock);
	dev->next=input_devices,input_devices=dev;
	handler=input_handlers;
	spinlock_unlock(&input_lock);
	for(;handler;handler=handler->next)
		if(handler_matches(handler,dev)&&handler->connect){
			int r=handler->connect(dev,handler->data);
			if(r){input_unregister_device(dev);return r;}
		}
	return 0;
}

int input_unregister_device(input_dev*dev){
	input_dev**at;
	input_handler*handler;
	input_event_data*events;
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&input_lock);
	for(at=&input_devices;*at&&*at!=dev;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&input_lock);
		RET(ENOENT);
	}
	*at=dev->next,dev->next=NULL;
	handler=input_handlers;
	spinlock_lock(&dev->event_lock);
	dev->registered=false;
	events=dev->events;
	spinlock_unlock(&dev->event_lock);
	spinlock_unlock(&input_lock);
	for(;handler;handler=handler->next)
		if(handler_matches(handler,dev)&&handler->disconnect)
			handler->disconnect(dev,handler->data);
	spinlock_lock(&dev->event_lock);
	dev->events=NULL;
	dev->event_head=dev->event_count=0;
	spinlock_unlock(&dev->event_lock);
	free(events);
	return 0;
}

input_dev*input_find_device(const char*name){
	input_dev*dev;
	if(unlikely(!name))return NULL;
	spinlock_lock(&input_lock);
	for(dev=input_devices;dev&&strcmp(dev->name,name);dev=dev->next);
	spinlock_unlock(&input_lock);
	return dev;
}

int input_register_handler(input_handler*handler){
	input_handler*it;
	input_dev*dev;
	if(unlikely(!handler||!handler->event))RET(EINVAL);
	spinlock_lock(&input_lock);
	for(it=input_handlers;it;it=it->next)if(it==handler)break;
	if(it||handler->registered){
		spinlock_unlock(&input_lock);
		RET(EEXIST);
	}
	handler->next=input_handlers,input_handlers=handler,handler->registered=true;
	dev=input_devices;
	spinlock_unlock(&input_lock);
	for(;dev;dev=dev->next)
		if(handler_matches(handler,dev)&&handler->connect){
			int r=handler->connect(dev,handler->data);
			if(r){input_unregister_handler(handler);return r;}
		}
	return 0;
}

int input_unregister_handler(input_handler*handler){
	input_handler**at;
	input_dev*dev;
	if(unlikely(!handler))RET(EINVAL);
	spinlock_lock(&input_lock);
	for(at=&input_handlers;*at&&*at!=handler;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&input_lock);
		RET(ENOENT);
	}
	*at=handler->next,handler->next=NULL,handler->registered=false;
	dev=input_devices;
	spinlock_unlock(&input_lock);
	for(;dev;dev=dev->next)
		if(handler_matches(handler,dev)&&handler->disconnect)
			handler->disconnect(dev,handler->data);
	return 0;
}

void input_event(input_dev*dev,unsigned type,unsigned code,int value){
	input_event_data event;
	input_handler*handler;
	unsigned index;
	if(unlikely(!dev))return;
	if(type!=EV_SYN&&!input_test_capability(dev,type,code))return;
	event=(input_event_data){
		.timestamp_ms=timer_read_milliseconds(),
		.type=(uint16_t)type,
		.code=(uint16_t)code,
		.value=value,
	};
	spinlock_lock(&dev->event_lock);
	if(unlikely(!dev->registered||!dev->events)){
		spinlock_unlock(&dev->event_lock);
		return;
	}
	event.sequence=dev->event_sequence++;
	if(dev->event_count==INPUT_EVENT_QUEUE_LEN){
		dev->event_head=(dev->event_head+1U)%INPUT_EVENT_QUEUE_LEN;
		dev->event_count--,dev->dropped_events++;
	}
	index=(dev->event_head+dev->event_count)%INPUT_EVENT_QUEUE_LEN;
	dev->events[index]=event,dev->event_count++;
	spinlock_unlock(&dev->event_lock);
	spinlock_lock(&input_lock);
	handler=input_handlers;
	spinlock_unlock(&input_lock);
	for(;handler;handler=handler->next)
		if(handler_matches(handler,dev))
			handler->event(dev,type,code,value,handler->data);
}

void input_report_key(input_dev*dev,unsigned code,bool pressed){
	input_event(dev,EV_KEY,code,pressed?1:0);
}

void input_report_rel(input_dev*dev,unsigned code,int value){
	if(value)input_event(dev,EV_REL,code,value);
}

void input_report_abs(input_dev*dev,unsigned code,int value){
	input_absinfo*info;
	if(unlikely(!dev||code>ABS_MAX))return;
	info=&dev->absinfo[code];
	if(info->minimum<info->maximum)
		value=MAX(info->minimum,MIN(info->maximum,value));
	info->value=value;
	input_event(dev,EV_ABS,code,value);
}

void input_report_switch(input_dev*dev,unsigned code,bool enabled){
	input_event(dev,EV_SW,code,enabled?1:0);
}

void input_report_msc(input_dev*dev,unsigned code,int value){
	input_event(dev,EV_MSC,code,value);
}

void input_sync(input_dev*dev){input_event(dev,EV_SYN,SYN_REPORT,0);}

size_t input_fetch_events(input_dev*dev,input_event_data*events,size_t count){
	size_t done=0;
	if(unlikely(!dev||(!events&&count)))return 0;
	spinlock_lock(&dev->event_lock);
	while(done<count&&dev->event_count){
		events[done++]=dev->events[dev->event_head];
		dev->event_head=(dev->event_head+1U)%INPUT_EVENT_QUEUE_LEN;
		dev->event_count--;
	}
	spinlock_unlock(&dev->event_lock);
	return done;
}

void input_flush_events(input_dev*dev){
	if(!dev)return;
	spinlock_lock(&dev->event_lock);
	dev->event_head=dev->event_count=0;
	spinlock_unlock(&dev->event_lock);
}

void*input_get_drvdata(input_dev*dev){return dev?dev->driver_data:NULL;}

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<time.h>
#include<kernel/time/timer.h>
#include"evdev-private.h"

unsigned evdev_mask_count(unsigned type){
	switch(type){
		case EV_SYN:return EV_CNT;
		case EV_KEY:return KEY_MAX+1U;
		case EV_REL:return REL_MAX+1U;
		case EV_ABS:return ABS_MAX+1U;
		case EV_MSC:return MSC_MAX+1U;
		case EV_SW:return SW_MAX+1U;
		case EV_LED:return LED_MAX+1U;
		case EV_SND:return SND_MAX+1U;
		case EV_FF:return FF_MAX+1U;
		default:return 0;
	}
}

bool evdev_client_event_allowed_locked(evdev_client*client,unsigned type,unsigned code){
	uint64_t*mask;
	unsigned count;
	if(!client||type==EV_SYN||type>=EV_CNT)return true;
	mask=client->masks[EV_SYN];
	if(mask&&!(mask[type/64U]&BIT(type%64U)))return false;
	if(!(count=evdev_mask_count(type))||code>=count)return true;
	mask=client->masks[type];
	return !mask||!!(mask[code/64U]&BIT(code%64U));
}

int evdev_event_init_clock(clockid_t clock,evdev_event*event,unsigned type,unsigned code,int value){
	timespec now={0};
	int r;
	if(!event)return EINVAL;
	r=kernel_clock_gettime(clock,&now);
	*event=(evdev_event){
		.tv_sec=(int64_t)now.tv_sec,
		.tv_usec=(int64_t)(now.tv_nsec/1000),
		.type=(uint16_t)type,
		.code=(uint16_t)code,
		.value=value,
	};
	return r;
}

void evdev_event_init(evdev_client*client,evdev_event*event,unsigned type,unsigned code,int value){
	(void)evdev_event_init_clock(client?client->clock_id:CLOCK_MONOTONIC,event,type,code,value);
}

evdev_event evdev_client_clock_event_locked(
	const evdev_client*client,const evdev_event*monotonic,
	const evdev_event*realtime,const evdev_event*boottime
){
	if(!monotonic)return (evdev_event){0};
	if(client&&client->clock_available){
		if(client->clock_id==CLOCK_REALTIME&&realtime)return *realtime;
		if(client->clock_id==CLOCK_BOOTTIME&&boottime)return *boottime;
	}
	return *monotonic;
}

evdev_device*evdev_device_get(evdev_device*device){
	bool live;
	uintn_t flags;
	if(!device)return NULL;
	flags=spinlock_lock_irqsave(&device->lock);
	live=device->refs!=0;
	if(live)device->refs++;
	spinlock_unlock_irqrestore(&device->lock,flags);
	return live?device:NULL;
}

void evdev_device_put(evdev_device*device){
	bool release=false;
	uintn_t flags;
	if(!device)return;
	flags=spinlock_lock_irqsave(&device->lock);
	if(device->refs)release=--device->refs==0;
	spinlock_unlock_irqrestore(&device->lock,flags);
	if(release)free(device);
}

static void evdev_client_append_locked(evdev_client*client,const evdev_event*event){
	unsigned index=(client->tail+client->count)%EVDEV_CLIENT_QUEUE_LEN;
	client->events[index]=*event;
	client->count++;
}

void evdev_client_queue_dropped_locked(evdev_client*client,const evdev_event*dropped){
	if(!client||!dropped)return;
	if(client->count==EVDEV_CLIENT_QUEUE_LEN){
		client->tail=0;
		client->count=client->ready_count=0;
	}
	if(!client->count)client->frame_started=false;
	evdev_client_append_locked(client,dropped);
}

bool evdev_client_queue_locked(evdev_client*client,const evdev_event*event){
	evdev_event dropped;
	if(!client||!event||client->revoked)return false;
	if(!evdev_client_event_allowed_locked(client,event->type,event->code))return false;
	if(event->type==EV_SYN&&event->code==SYN_REPORT&&client->count==client->ready_count)
		return false;
	if(client->count==EVDEV_CLIENT_QUEUE_LEN){
		dropped=*event;
		dropped.type=EV_SYN,dropped.code=SYN_DROPPED,dropped.value=0;
		client->tail=0;
		client->count=client->ready_count=0;
		client->frame_started=false;
		client->dropped_events++;
		evdev_client_append_locked(client,&dropped);
	}
	evdev_client_append_locked(client,event);
	if(event->type==EV_SYN&&event->code==SYN_REPORT){
		client->ready_count=client->count;
		return true;
	}
	return false;
}

size_t evdev_client_read_locked(evdev_client*client,evdev_event*events,size_t count){
	size_t done=0;
	if(!client||(!events&&count))return 0;
	while(done<count&&client->ready_count){
		evdev_event*event=&client->events[client->tail];
		client->frame_started=event->type!=EV_SYN||event->code!=SYN_REPORT;
		events[done++]=*event;
		client->tail=(client->tail+1U)%EVDEV_CLIENT_QUEUE_LEN;
		client->count--;
		client->ready_count--;
	}
	return done;
}

void evdev_client_flush_type_locked(evdev_client*client,unsigned type){
	unsigned original_count,kept=0,ready=0;
	bool packet_has_event;
	if(!client||type==EV_SYN)return;
	original_count=client->count;
	/* Unlike Linux's unconditional num=1 sentinel, preserve only a genuinely consumed prefix. */
	packet_has_event=client->frame_started;
	for(unsigned offset=0;offset<original_count;offset++){
		unsigned source=(client->tail+offset)%EVDEV_CLIENT_QUEUE_LEN;
		unsigned target=(client->tail+kept)%EVDEV_CLIENT_QUEUE_LEN;
		evdev_event event=client->events[source];
		bool report=event.type==EV_SYN&&event.code==SYN_REPORT;
		if(event.type==type||(report&&!packet_has_event))continue;
		if(target!=source)client->events[target]=event;
		kept++;
		if(report){
			packet_has_event=false;
			ready=kept;
		}else packet_has_event=true;
	}
	client->count=kept;
	client->ready_count=ready;
}

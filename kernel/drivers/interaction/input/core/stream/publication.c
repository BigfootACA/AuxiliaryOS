/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-stream-private.h"
#include<string.h>

static void dropped_add(input_subscription*subscription,size_t count){
	subscription->dropped=count>UINT64_MAX-subscription->dropped?UINT64_MAX:subscription->dropped+count;
}

void input_stream_signal_locked(input_subscription*subscription){
	wait_queue_wake_all(&subscription->ready);
	if(subscription->wake)subscription->wake(subscription->context);
}

void input_stream_resync_locked(input_subscription*subscription,uint64_t timestamp,uint64_t sequence){
	bool was_ready=subscription->available!=0;
	dropped_add(subscription,subscription->count);
	subscription->head=0;
	subscription->count=subscription->available=2;
	subscription->overflowing=false;
	subscription->events[0]=(input_event_data){
		.timestamp_ms=timestamp,
		.sequence=sequence,
		.type=EV_SYN,
		.code=SYN_DROPPED,
	};
	subscription->events[1]=subscription->events[0];
	subscription->events[1].code=SYN_REPORT;
	if(!was_ready)input_stream_signal_locked(subscription);
}

static void cache_event(input_endpoint*endpoint,const input_dev*dev,const input_event_data*event){
	input_stream_state*state=&endpoint->state;
	unsigned code=event->code;
	state->sequence=dev->event_sequence;
	endpoint->timestamp_ms=event->timestamp_ms;
	if(event->type==EV_KEY&&code<=KEY_MAX)
		state->keys[code/64U]=dev->keystate[code/64U];
	else if(event->type==EV_LED&&code<=LED_MAX)
		state->leds[code/64U]=dev->ledstate[code/64U];
	else if(event->type==EV_ABS&&code<=ABS_MAX){
		state->absolute[code]=dev->absinfo[code].value;
		endpoint->record.absinfo[code].value=state->absolute[code];
		state->mt_slot=dev->mt_slot;
		if(code>=INPUT_MT_VALUE_MIN&&code<=INPUT_MT_VALUE_MAX&&state->mt_slot<state->mt_slot_count){
			state->mt_values[state->mt_slot][code-INPUT_MT_VALUE_MIN]=dev->mt_values[state->mt_slot][code-INPUT_MT_VALUE_MIN];
			if(code==ABS_MT_TRACKING_ID)state->mt_tracking_id[state->mt_slot]=dev->mt_tracking_id[state->mt_slot];
		}
	}
}

static void publish_event(input_subscription*subscription,const input_event_data*event){
	bool report=event->type==EV_SYN&&event->code==SYN_REPORT;
	if(event->type==EV_SYN&&event->code==SYN_DROPPED){
		dropped_add(subscription,subscription->count+1);
		subscription->head=subscription->count=subscription->available=0;
		subscription->overflowing=true;
		return;
	}
	if(subscription->overflowing){
		dropped_add(subscription,1);
		if(report)input_stream_resync_locked(subscription,event->timestamp_ms,event->sequence);
		return;
	}
	if(subscription->count==subscription->capacity){
		dropped_add(subscription,subscription->count+1);
		subscription->head=subscription->count=subscription->available=0;
		subscription->overflowing=true;
		if(report)input_stream_resync_locked(subscription,event->timestamp_ms,event->sequence);
		return;
	}
	subscription->events[(subscription->head+subscription->count)%subscription->capacity]=*event;
	subscription->count++;
	if(report){
		bool was_ready=subscription->available!=0;
		subscription->available=subscription->count;
		if(!was_ready)input_stream_signal_locked(subscription);
	}
}

void input_stream_publish_locked(input_dev*dev,const input_event_data*event){
	input_endpoint*endpoint=dev->endpoint;
	if(!endpoint)return;
	spinlock_lock(&endpoint->lock);
	cache_event(endpoint,dev,event);
	for(input_subscription*subscription=endpoint->subscribers;subscription;subscription=subscription->next){
		if(endpoint->paused)dropped_add(subscription,1);
		else publish_event(subscription,event);
	}
	spinlock_unlock(&endpoint->lock);
}

void input_stream_grab_locked(input_dev*dev,bool paused){
	input_endpoint*endpoint=dev->endpoint;
	if(!endpoint)return;
	spinlock_lock(&endpoint->lock);
	if(endpoint->paused!=paused){
		endpoint->paused=paused;
		for(input_subscription*subscription=endpoint->subscribers;subscription;subscription=subscription->next){
			if(paused){
				dropped_add(subscription,subscription->count);
				subscription->head=subscription->count=subscription->available=0;
				subscription->overflowing=false;
			}else input_stream_resync_locked(subscription,endpoint->timestamp_ms,endpoint->state.sequence);
		}
	}
	spinlock_unlock(&endpoint->lock);
}

void input_stream_disconnect_locked(input_dev*dev){
	input_endpoint*endpoint=dev->endpoint;
	if(!endpoint)return;
	spinlock_lock(&endpoint->lock);
	endpoint->record.connected=false;
	endpoint->state.disconnected=true;
	for(input_subscription*subscription=endpoint->subscribers;subscription;subscription=subscription->next){
		dropped_add(subscription,subscription->count-subscription->available);
		subscription->count=subscription->available;
		subscription->overflowing=false;
		input_stream_signal_locked(subscription);
	}
	dev->endpoint=NULL;
	spinlock_unlock(&endpoint->lock);
}

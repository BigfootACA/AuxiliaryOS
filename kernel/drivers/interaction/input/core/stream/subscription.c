/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-stream-private.h"
#include<errno.h>
#include<stdlib.h>
#include<kernel/time/timer.h>

int input_stream_subscribe(
	input_endpoint*endpoint,size_t capacity,input_stream_wake wake,void*context,
	input_subscription**out,input_stream_state*initial_state
){
	input_subscription*subscription;
	int r=0;
	if(!endpoint||!out||!initial_state||capacity<2||capacity>INPUT_STREAM_CAPACITY_MAX)return EINVAL;
	*out=NULL;
	if(!(subscription=zalloc(sizeof(*subscription))))return ENOMEM;
	subscription->events=malloc(capacity*sizeof(*subscription->events));
	if(!subscription->events){
		free(subscription);
		return ENOMEM;
	}
	subscription->endpoint=input_endpoint_ref(endpoint);
	if(!subscription->endpoint){
		free(subscription->events);
		free(subscription);
		return EOVERFLOW;
	}
	subscription->capacity=capacity;
	subscription->wake=wake;
	subscription->context=context;
	subscription->ready=(wait_queue)wait_queue_initiator("input-stream");
	uintn_t flags=spinlock_lock_irqsave(&endpoint->lock);
	if(endpoint->state.disconnected||!endpoint->published)r=ENODEV;
	else if(endpoint->subscriber_count>=INPUT_STREAM_SUBSCRIBERS_MAX)r=ENOSPC;
	else{
		*initial_state=endpoint->state;
		subscription->next=endpoint->subscribers;
		endpoint->subscribers=subscription;
		endpoint->subscriber_count++;
		*out=subscription;
	}
	spinlock_unlock_irqrestore(&endpoint->lock,flags);
	if(r){
		input_endpoint_put(subscription->endpoint);
		free(subscription->events);
		free(subscription);
	}
	return r;
}

int input_stream_read(input_subscription*subscription,input_event_data*events,size_t capacity,size_t*read){
	size_t count;
	int r=0;
	if(!subscription||!read||(!events&&capacity))return EINVAL;
	*read=0;
	if(!capacity)return 0;
	input_endpoint*endpoint=subscription->endpoint;
	uintn_t flags=spinlock_lock_irqsave(&endpoint->lock);
	count=MIN(capacity,subscription->available);
	if(!count)r=endpoint->state.disconnected?ENODEV:EAGAIN;
	else{
		for(size_t index=0;index<count;index++)events[index]=subscription->events[(subscription->head+index)%subscription->capacity];
		subscription->head=(subscription->head+count)%subscription->capacity;
		subscription->count-=count;
		subscription->available-=count;
	}
	spinlock_unlock_irqrestore(&endpoint->lock,flags);
	*read=count;
	return r;
}

int input_stream_status(input_subscription*subscription,input_subscription_status*status){
	if(!subscription||!status)return EINVAL;
	input_endpoint*endpoint=subscription->endpoint;
	uintn_t flags=spinlock_lock_irqsave(&endpoint->lock);
	status->available=subscription->available;
	status->dropped=subscription->dropped;
	status->disconnected=endpoint->state.disconnected;
	spinlock_unlock_irqrestore(&endpoint->lock,flags);
	return 0;
}

int input_stream_reset(input_subscription*subscription,uint32_t types,
	input_stream_state*state_out){
	size_t removed=0;
	if(!subscription||!state_out)return EINVAL;
	input_endpoint*endpoint=subscription->endpoint;
	uintn_t flags=spinlock_lock_irqsave(&endpoint->lock);
	if(types==UINT32_MAX){
		subscription->head=subscription->count=subscription->available=0;
		subscription->dropped=0;
		subscription->overflowing=false;
	}else{
		size_t old_available=subscription->available;
		size_t old_count=subscription->count;
		size_t out=0;
		for(size_t index=0;index<old_count;index++){
			input_event_data event=subscription->events[
				(subscription->head+index)%subscription->capacity];
			if(index<old_available&&event.type<=31&&
			   (types&BIT(event.type)))removed++;
			else subscription->events[(subscription->head+out++)%
				subscription->capacity]=event;
		}
		subscription->count=out;
		subscription->available=old_available-removed;
		subscription->dropped+=removed;
	}
	*state_out=endpoint->state;
	spinlock_unlock_irqrestore(&endpoint->lock,flags);
	return 0;
}

int input_stream_wait(input_subscription*subscription,uint64_t timeout_ms){
	int r=0;
	if(!subscription)return EINVAL;
	input_endpoint*endpoint=subscription->endpoint;
	uint64_t now=timer_read_milliseconds();
	uint64_t deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	uintn_t flags=spinlock_lock_irqsave(&endpoint->lock);
	while(!subscription->available){
		if(endpoint->state.disconnected){
			r=ENODEV;
			break;
		}
		now=timer_read_milliseconds();
		if(!timeout_ms||now>=deadline){
			r=ETIMEDOUT;
			break;
		}
		r=wait_queue_wait_guarded_irqsave_timeout(&subscription->ready,&endpoint->lock,&flags,deadline-now);
		if(r){
			if(subscription->available)r=0;
			else if(endpoint->state.disconnected)r=ENODEV;
			break;
		}
	}
	spinlock_unlock_irqrestore(&endpoint->lock,flags);
	return r;
}

void input_stream_unsubscribe(input_subscription*subscription){
	if(!subscription)return;
	input_endpoint*endpoint=subscription->endpoint;
	uintn_t flags=spinlock_lock_irqsave(&endpoint->lock);
	input_subscription**at;
	for(at=&endpoint->subscribers;*at&&*at!=subscription;at=&(*at)->next);
	if(*at){
		*at=subscription->next;
		endpoint->subscriber_count--;
	}
	/* The same lock serializes publication and its synchronous wake callback. */
	spinlock_unlock_irqrestore(&endpoint->lock,flags);
	input_endpoint_put(endpoint);
	free(subscription->events);
	free(subscription);
}

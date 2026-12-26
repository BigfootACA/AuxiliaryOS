/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible epoll built on file poll callbacks and multi-queue waits.
 */

#include"epoll-private.h"

spinlock epoll_lock=spinlock_initiator;
epoll_instance*epoll_instances;
static uint64_t epoll_next_delivery_token=1;

int epoll_resize_array(void**array,size_t old,size_t count,size_t size){
	void*grown;
	if(unlikely(!array||!size||count>SIZE_MAX/size))return ENOMEM;
	if(unlikely(!(grown=kvrealloc(*array,old*size,count*size))))return ENOMEM;
	*array=grown;
	return 0;
}

epoll_instance*epoll_from_file(file*fo){
	if(!fo||fo->ops!=&epoll_file_ops)return NULL;
	return fo->private;
}

bool file_is_epoll(file*fo){
	return fo&&fo->ops==&epoll_file_ops;
}

epoll_instance*epoll_instance_get_locked(epoll_instance*ep){
	if(unlikely(!ep||!ep->refs||ep->refs==SIZE_MAX))return NULL;
	ep->refs++;
	return ep;
}

void epoll_instance_put(epoll_instance*ep){
	bool last;
	if(unlikely(!ep))return;
	spinlock_lock(&epoll_lock);
	if(WARN_ON(!ep->refs)){
		spinlock_unlock(&epoll_lock);
		return;
	}
	last=--ep->refs==0;
	spinlock_unlock(&epoll_lock);
	if(last)free(ep);
}

epoll_watch*epoll_find_locked(
	epoll_instance*ep,file*target,int fd
){
	epoll_watch*watch;
	for(watch=ep?ep->watches:NULL;watch;watch=watch->next)
		if(watch->target==target&&watch->fd==fd)return watch;
	return NULL;
}

static bool epoll_graph_valid_from_locked(
	epoll_instance*ep,epoll_instance**stack,unsigned depth,size_t*budget
){
	epoll_watch*watch;
	unsigned i;
	if(unlikely(!ep||!budget||!*budget||depth>EPOLL_NEST_MAX))return false;
	(*budget)--;
	for(i=0;i<depth;i++)if(stack[i]==ep)return false;
	stack[depth]=ep;
	for(watch=ep->watches;watch;watch=watch->next){
		epoll_instance*next=epoll_from_file(watch->target);
		if(next&&!epoll_graph_valid_from_locked(next,stack,depth+1,budget))
			return false;
	}
	return true;
}

bool epoll_graph_valid_locked(void){
	epoll_instance*ep,*stack[EPOLL_NEST_MAX+1];
	for(ep=epoll_instances;ep;ep=ep->next){
		size_t budget=EPOLL_GRAPH_VISIT_MAX;
		if(!epoll_graph_valid_from_locked(ep,stack,0,&budget))return false;
	}
	return true;
}

static uint64_t epoll_source_signature(
	poll_table*table,uint32_t event_mask,uint32_t reported
){
	uint64_t hash=1469598103934665603ULL;
	size_t i,used=0;
	for(i=0;i<table->count;i++){
		uint32_t key=(table->keys?table->keys[i]:UINT32_MAX)&event_mask;
		uint64_t pointer,generation;
		if(!key)continue;
		used++;
		pointer=(uint64_t)(uintptr_t)table->queues[i];
		/*
		* The registration snapshot is for lost-wakeup detection. Edge state
		* must include wakes that raced the callback's readiness check, or the
		* next epoll_wait would report that same edge a second time.
		*/
		generation=__atomic_load_n(
			&table->queues[i]->generation,__ATOMIC_ACQUIRE
		);
		hash^=pointer;
		hash*=1099511628211ULL;
		hash^=generation;
		hash*=1099511628211ULL;
		hash^=key;
		hash*=1099511628211ULL;
	}
	return hash^(uint64_t)used^((uint64_t)reported<<32);
}

static size_t epoll_snapshot_locked(
	epoll_instance*ep,epoll_snapshot*out,size_t capacity
){
	epoll_watch*watch,*start;
	bool cursor_valid=false;
	size_t count=0;
	for(watch=ep->watches;watch;watch=watch->next)
		if(watch==ep->cursor){
			cursor_valid=true;
			break;
		}
	start=cursor_valid?ep->cursor:ep->watches;
	if(!start)return 0;
	watch=start;
	do{
		out[count]=(epoll_snapshot){
			.target=file_ref(watch->target),
			.fd=watch->fd,
			.event=watch->event,
			.disabled=watch->disabled,
		};
		count++;
		watch=watch->next?:ep->watches;
	}while(watch&&watch!=start&&count<capacity);
	return count;
}

static void epoll_snapshot_release(epoll_snapshot*out,size_t count){
	for(size_t i=0;i<count;i++)file_unref(out[i].target);
}

static int epoll_take_snapshot(
	epoll_instance*ep,epoll_snapshot**out,size_t*count
){
	epoll_snapshot*snapshot=NULL;
	size_t capacity=0,needed;
	if(unlikely(!ep||!out||!count))return EINVAL;
	*out=NULL,*count=0;
	for(;;){
		epoll_watch*watch;
		needed=0;
		spinlock_lock(&epoll_lock);
		if(!ep->closed)for(watch=ep->watches;watch;watch=watch->next){
			if(unlikely(needed==SIZE_MAX)){
				spinlock_unlock(&epoll_lock);
				kvfree(snapshot);
				return ENOMEM;
			}
			needed++;
		}
		if(needed<=capacity){
			if(needed)*count=epoll_snapshot_locked(ep,snapshot,capacity);
			spinlock_unlock(&epoll_lock);
			*out=snapshot;
			return 0;
		}
		spinlock_unlock(&epoll_lock);
		if(unlikely(epoll_resize_array(
			(void**)&snapshot,capacity,needed,sizeof(*snapshot)
		)!=0)){
			kvfree(snapshot);
			return ENOMEM;
		}
		capacity=needed;
	}
}

int epoll_scan(
	epoll_instance*ep,poll_table*outer,struct epoll_event*events,
	uint64_t*delivery_ids,
	int maxevents,bool consume,epoll_scan_context*context
){
	epoll_scan_context root={0};
	epoll_snapshot*snapshot=NULL;
	void**source_owners=NULL;
	poll_owner_get_t*source_owner_get=NULL;
	poll_owner_put_t*source_owner_put=NULL;
	wait_queue**sources=NULL;
	uint64_t*source_generations=NULL;
	uint32_t*source_keys=NULL;
	bool*sources_exclusive=NULL;
	bool allocation_failed;
	size_t count=0,i,source_capacity=EPOLL_SOURCE_INITIAL;
	int ready=0,error=0;
	if(unlikely(!ep))return -EINVAL;
	if(!context)context=&root;
	if(unlikely(context->depth>EPOLL_NEST_MAX)){
		if(outer)outer->error=ELOOP;
		return -ELOOP;
	}
	for(unsigned ancestor=0;ancestor<context->depth;ancestor++)
		if(unlikely(context->ancestors[ancestor]==ep)){
			if(outer)outer->error=ELOOP;
			return -ELOOP;
		}
	context->ancestors[context->depth++]=ep;
	sources=zalloc(sizeof(*sources)*EPOLL_SOURCE_INITIAL);
	source_owners=zalloc(sizeof(*source_owners)*EPOLL_SOURCE_INITIAL);
	source_owner_get=zalloc(sizeof(*source_owner_get)*EPOLL_SOURCE_INITIAL);
	source_owner_put=zalloc(sizeof(*source_owner_put)*EPOLL_SOURCE_INITIAL);
	source_generations=zalloc(sizeof(*source_generations)*EPOLL_SOURCE_INITIAL);
	source_keys=zalloc(sizeof(*source_keys)*EPOLL_SOURCE_INITIAL);
	sources_exclusive=zalloc(sizeof(*sources_exclusive)*EPOLL_SOURCE_INITIAL);
	allocation_failed=!sources||!source_owners||!source_owner_get||!source_owner_put||!source_generations||!source_keys||!sources_exclusive;
	if(unlikely(allocation_failed)){
		kvfree(snapshot);
		kvfree(sources);
		kvfree(source_owners);
		kvfree(source_owner_get);
		kvfree(source_owner_put);
		kvfree(source_generations);
		kvfree(source_keys);
		kvfree(sources_exclusive);
		if(outer)outer->error=ENOMEM;
		context->depth--;
		return -ENOMEM;
	}
	if(unlikely((error=epoll_take_snapshot(ep,&snapshot,&count))!=0)){
		kvfree(sources);
		kvfree(source_owners);
		kvfree(source_owner_get);
		kvfree(source_owner_put);
		kvfree(source_generations);
		kvfree(source_keys);
		kvfree(sources_exclusive);
		if(outer)outer->error=error;
		context->depth--;
		return -error;
	}
	if(outer)poll_wait_key(
		ep->owner,&ep->control_wait,outer,POLLIN|POLLRDNORM|POLLHUP
	);
	for(i=0;i<count;i++){
		poll_table local={
			.queues=sources,
			.owners=source_owners,
			.owner_get=source_owner_get,
			.owner_put=source_owner_put,
			.generations=source_generations,
			.keys=source_keys,
			.exclusive=sources_exclusive,
			.capacity=source_capacity,
			.growable=true,
			.scan_context=context,
		};
		uint32_t mask,reported;
		uint64_t signature,delivery_id=0;
		bool deliver;
		if(snapshot[i].disabled)continue;
		mask=file_poll(snapshot[i].target,&local);
		sources=local.queues;source_owners=local.owners;
		source_owner_get=local.owner_get;source_owner_put=local.owner_put;
		source_generations=local.generations;source_keys=local.keys;
		sources_exclusive=local.exclusive;source_capacity=local.capacity;
		if(local.error){
			if(outer)outer->error=local.error;
			error=local.error;
			poll_table_release(&local);
			break;
		}
		if(outer)for(size_t j=0;j<local.count;j++){
			poll_wait_ref_key(
				local.queues[j],outer,local.owners[j],
				local.owner_get[j],local.owner_put[j],
				(snapshot[i].event.events&EPOLLEXCLUSIVE)!=0,
				local.keys?local.keys[j]:UINT32_MAX
			);
		}
		if(outer&&outer->error){
			error=outer->error;
			poll_table_release(&local);
			break;
		}
		reported=mask&(snapshot[i].event.events|EPOLL_ALWAYS);
		signature=epoll_source_signature(
			&local,snapshot[i].event.events|EPOLL_ALWAYS,reported
		);
		spinlock_lock(&epoll_lock);
		epoll_watch*watch=epoll_find_locked(
			ep,snapshot[i].target,snapshot[i].fd
		);
		if(watch&&watch->event.events==snapshot[i].event.events&&watch->event.data.u64==snapshot[i].event.data.u64&&!watch->disabled){
			deliver=reported!=0;
			if(deliver&&(watch->event.events&EPOLLET))
				deliver=!watch->edge_ready||watch->signature!=signature;
			if(!reported){
				watch->signature=0;
				watch->edge_ready=false;
				watch->delivery_token=0;
			}
			if(consume&&deliver){
				watch->signature=signature;
				watch->edge_ready=true;
				if(watch->event.events&EPOLLONESHOT)watch->disabled=true;
				ep->cursor=watch->next?:ep->watches;
				delivery_id=epoll_next_delivery_token++;
				if(unlikely(!epoll_next_delivery_token))
					epoll_next_delivery_token=1;
				watch->delivery_token=delivery_id;
			}
		}else deliver=false;
		spinlock_unlock(&epoll_lock);
		poll_table_release(&local);
		if(!deliver)continue;
		if(events&&ready<maxevents){
			events[ready]=snapshot[i].event;
			events[ready].events=reported;
			if(delivery_ids)delivery_ids[ready]=delivery_id;
		}
		ready++;
		if(events&&ready>=maxevents)break;
	}
	if(error&&consume&&ready>0&&delivery_ids)
		epoll_restore_deliveries(ep,delivery_ids,(size_t)ready);
	epoll_snapshot_release(snapshot,count);
	kvfree(source_generations);
	kvfree(source_keys);
	kvfree(source_owner_put);
	kvfree(source_owner_get);
	kvfree(source_owners);
	kvfree(sources);
	kvfree(sources_exclusive);
	kvfree(snapshot);
	context->depth--;
	return error?-error:ready;
}

uint32_t epoll_file_poll(file*fo,poll_table*table){
	epoll_instance*ep=epoll_from_file(fo);
	int ready;
	if(unlikely(!ep))return POLLNVAL;
	spinlock_lock(&epoll_lock);
	if(ep->closed){
		spinlock_unlock(&epoll_lock);
		return POLLHUP;
	}
	spinlock_unlock(&epoll_lock);
	ready=epoll_scan(
		ep,table,NULL,NULL,0,false,
		table?(epoll_scan_context*)table->scan_context:NULL
	);
	return ready>0?POLLIN|POLLRDNORM:(ready<0?POLLERR:0);
}

void epoll_restore_deliveries(
	epoll_instance*ep,const uint64_t*ids,size_t count
){
	epoll_watch*watch;
	bool cursor_restored=false,restored=false;
	if(unlikely(!ep||!ids||!count))return;
	spinlock_lock(&epoll_lock);
	for(size_t i=0;i<count;i++){
		if(!ids[i])continue;
		for(watch=ep->watches;watch;watch=watch->next){
			if(watch->delivery_token!=ids[i])continue;
			watch->edge_ready=false;
			watch->disabled=false;
			watch->signature=0;
			watch->delivery_token=0;
			restored=true;
			if(!cursor_restored){
				ep->cursor=watch;
				cursor_restored=true;
			}
			break;
		}
	}
	spinlock_unlock(&epoll_lock);
	if(restored)wait_queue_wake(&ep->control_wait);
}

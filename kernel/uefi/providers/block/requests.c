/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-private.h"
#include<kernel/time/timer.h>
#include<errno.h>

void efi_block_request_put(efi_block_request*request){
	if(!request||__atomic_sub_fetch(&request->refs,1,__ATOMIC_ACQ_REL))return;
	if(request->event)efi_event_release(request->domain,request->event);
	if(request->disk)blk_disk_put(request->disk);
	free(request);
}

static void finish_request(efi_block_state*state,efi_block_request*request,efi_status status){
	spinlock_lock(&state->queue_lock);
	if(__atomic_load_n(&request->cancelled,__ATOMIC_ACQUIRE)||state->stopping)status=EFI_ABORTED;
	request->state=EFI_MEDIA_COMPLETING;
	spinlock_unlock(&state->queue_lock);
	if(request->token){
		uintn_t address=request->token+offsetof(efi_block_io2_token,status);
		if(mm_copy_to_user(request->domain->mm,address,&status,sizeof(status)))status=EFI_INVALID_PARAMETER;
		/* This is the last token write. Release its ownership before waking
		 * the EFI consumer, which may immediately reuse the same token.
		 * Keep the request tracked until notification and disk pins drain. */
		spinlock_lock(&state->queue_lock);
		request->token=0;
		spinlock_unlock(&state->queue_lock);
	}
	if(request->event){
		(void)efi_event_signal_pin(request->domain,request->event);
		efi_event_release(request->domain,request->event);
		request->event=NULL;
	}
	blk_disk_put(request->disk);
	request->disk=NULL;
	spinlock_lock(&state->queue_lock);
	list_obj_strip(&state->requests,&request->node);
	state->request_count--;
	request->status=status;
	request->state=EFI_MEDIA_DONE;
	complete(&request->done);
	wait_queue_wake_all(&state->changed);
	spinlock_unlock(&state->queue_lock);
}

static bool wait_request(efi_block_state*state){
	uint64_t deadline=timer_read_milliseconds()+EFI_BLOCK_WORKER_IDLE_MS;
	while(!state->queue&&!state->stopping){
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline)break;
		int error=wait_queue_wait_guarded_timeout(&state->changed,&state->queue_lock,deadline-now);
		if(error&&error!=ETIMEDOUT){
			spinlock_unlock(&state->queue_lock);
			task_yield();
			spinlock_lock(&state->queue_lock);
		}
	}
	return state->queue!=NULL;
}

static int request_worker(void*data){
	efi_block_state*state=data;
	efi_domain*domain=state->domain;
	for(;;){
		spinlock_lock(&state->queue_lock);
#ifdef CONFIG_SELFTEST
		if(!state->queue&&!state->stopping&&state->test_idle){
			void(*idle)(void*)=state->test_idle;
			void*data=state->test_idle_data;
			state->test_idle=NULL;
			state->test_idle_data=NULL;
			spinlock_unlock(&state->queue_lock);
			idle(data);
			spinlock_lock(&state->queue_lock);
		}
#endif
		/* Keep the FIFO worker across sequential calls without an unbounded
		 * domain reference. The same guarded wait handles enqueue and stop;
		 * cancellation/destruction need not wait for the idle deadline. */
		if(!state->queue&&!wait_request(state)){
			state->worker_present=false;
			wait_queue_wake_all(&state->changed);
			spinlock_unlock(&state->queue_lock);
			/* No state access after publishing idle: destruction can now proceed. */
			efi_domain_unref(domain);
			return 0;
		}
		list*node=list_first(state->queue);
		efi_block_request*request=container_of(node,efi_block_request,queue_node);
		list_obj_strip(&state->queue,&request->queue_node);
		request->state=EFI_MEDIA_RUNNING;
		if(state->stopping)__atomic_store_n(&request->cancelled,true,__ATOMIC_RELEASE);
		spinlock_unlock(&state->queue_lock);
		efi_status status=efi_block_transfer(request);
		finish_request(state,request,status);
		efi_block_request_put(request);
	}
}

efi_status efi_block_submit(efi_block_state*state,efi_block_request*request,bool asynchronous){
	task*worker=NULL;
	int r;
	completion_init(&request->done,"efi-media-request");
	if((r=mutex_lock(&state->worker_start_lock))!=0)return efi_block_errno(r);
	spinlock_lock(&state->queue_lock);
	bool start=!state->worker_present;
	if(state->stopping||state->request_count>=EFI_BLOCK_REQUEST_LIMIT){
		spinlock_unlock(&state->queue_lock);
		mutex_unlock(&state->worker_start_lock);
		return state->stopping?EFI_ABORTED:EFI_OUT_OF_RESOURCES;
	}
	if(request->token)for(list*l=list_first(state->requests);l;l=list_next(l)){
		container_val(pending,l,efi_block_request,node);
		if(pending->token==request->token){
			spinlock_unlock(&state->queue_lock);
			mutex_unlock(&state->worker_start_lock);
			return EFI_INVALID_PARAMETER;
		}
	}
	if(!start){
		__atomic_add_fetch(&request->refs,1,__ATOMIC_RELAXED);
		list_obj_add(&state->requests,&request->node);
		list_obj_add(&state->queue,&request->queue_node);
		state->request_count++;
		wait_queue_wake_all(&state->changed);
	}
	spinlock_unlock(&state->queue_lock);
	if(!start)mutex_unlock(&state->worker_start_lock);
	if(start){
		efi_domain_ref(state->domain);
		worker=task_create_kernel("efi-media",request_worker,state);
		if(!worker){
			efi_domain_unref(state->domain);
			mutex_unlock(&state->worker_start_lock);
			return EFI_OUT_OF_RESOURCES;
		}
		(void)task_set_oom_score_adj(worker,OOM_SCORE_ADJ_MIN);
	}
	if(start){
		__atomic_add_fetch(&request->refs,1,__ATOMIC_RELAXED);
		spinlock_lock(&state->queue_lock);
		list_obj_add(&state->requests,&request->node);
		list_obj_add(&state->queue,&request->queue_node);
		state->request_count++;
		state->worker_present=true;
		spinlock_unlock(&state->queue_lock);
	}
	if(start&&task_start(worker)){
		spinlock_lock(&state->queue_lock);
		list_obj_strip(&state->requests,&request->node);
		list_obj_strip(&state->queue,&request->queue_node);
		state->request_count--;
		state->worker_present=false;
		wait_queue_wake_all(&state->changed);
		spinlock_unlock(&state->queue_lock);
		task_free(worker);
		efi_block_request_put(request);
		efi_domain_unref(state->domain);
		mutex_unlock(&state->worker_start_lock);
		return EFI_OUT_OF_RESOURCES;
	}
	if(start)mutex_unlock(&state->worker_start_lock);
	if(asynchronous)return EFI_SUCCESS;
	while(wait_for_completion(&request->done))task_yield();
	return request->status;
}

static bool matches(const efi_block_request*request,const efi_block_device*device,bool whole){
	if(!device)return true;
	return whole?request->device->root_id==device->root_id:request->device==device;
}

static void mark_cancelled_locked(efi_block_state*state,const efi_block_device*device,bool whole){
	for(list*l=list_first(state->requests);l;l=list_next(l)){
		container_val(request,l,efi_block_request,node);
		if(matches(request,device,whole)&&request->state<EFI_MEDIA_COMPLETING)
			__atomic_store_n(&request->cancelled,true,__ATOMIC_RELEASE);
	}
	wait_queue_wake_all(&state->changed);
}

void efi_block_cancel_domain(efi_domain*domain,void*data){
	(void)domain;
	efi_block_state*state=data;
	spinlock_lock(&state->queue_lock);
	state->stopping=true;
	mark_cancelled_locked(state,NULL,true);
	spinlock_unlock(&state->queue_lock);
}

void efi_block_cancel(efi_block_state*state,const efi_block_device*device,bool whole){
	spinlock_lock(&state->queue_lock);
	mark_cancelled_locked(state,device,whole);
	for(;;){
		bool pending=false;
		for(list*l=list_first(state->requests);l;l=list_next(l)){
			container_val(request,l,efi_block_request,node);
			if(matches(request,device,whole))pending=true;
		}
		if(!pending)break;
		if(wait_queue_wait_guarded(&state->changed,&state->queue_lock)){
			spinlock_unlock(&state->queue_lock);
			task_yield();
			spinlock_lock(&state->queue_lock);
		}
	}
	spinlock_unlock(&state->queue_lock);
}

void efi_block_quiesce(efi_domain*domain,void*data){
	efi_block_state*state=data;
	efi_block_cancel_domain(domain,state);
	efi_block_cancel(state,NULL,true);
	spinlock_lock(&state->queue_lock);
	while(state->worker_present){
		if(wait_queue_wait_guarded(&state->changed,&state->queue_lock)){
			spinlock_unlock(&state->queue_lock);
			task_yield();
			spinlock_lock(&state->queue_lock);
		}
	}
	spinlock_unlock(&state->queue_lock);
}

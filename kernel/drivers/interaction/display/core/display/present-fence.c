/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"display-core.h"
#include<kernel/interaction/display/display-present.h>

struct display_fence{
	spinlock lock;
	completion changed;
	unsigned refs;
	display_fence_state state;
	display_fence_callback*callbacks;
	gfx2d_queue*producer_queue;
	uint64_t producer_sequence;
};

display_fence*display_fence_create(void){
	display_fence*fence=zalloc(sizeof(*fence));
	if(!fence)return NULL;
	spinlock_init(&fence->lock);
	completion_init(&fence->changed,"display-fence");
	fence->refs=1;
	return fence;
}

void display_fence_get(display_fence*fence){
	if(fence)__atomic_add_fetch(&fence->refs,1,__ATOMIC_RELAXED);
}

void display_fence_put(display_fence*fence){
	if(fence&&!__atomic_sub_fetch(&fence->refs,1,__ATOMIC_ACQ_REL))free(fence);
}

int display_fence_get_state(display_fence*fence,display_fence_state*state){
	if(!fence||!state)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&fence->lock);
	*state=fence->state;
	spinlock_unlock_irqrestore(&fence->lock,flags);
	return 0;
}

int display_fence_wait(display_fence*fence,int timeout_ms){
	display_fence_state state;
	if(!fence||timeout_ms< -1)return EINVAL;
	display_fence_get_state(fence,&state);
	if(!state.complete){
		if(!timeout_ms)return EAGAIN;
		int r=timeout_ms<0?wait_for_completion(&fence->changed):
			wait_for_completion_timeout(&fence->changed,(uint64_t)timeout_ms);
		if(r)return r;
		display_fence_get_state(fence,&state);
	}
	return state.complete?state.error:EAGAIN;
}

int display_fence_add_callback(display_fence*fence,display_fence_callback*callback){
	int r=0;
	if(!fence||!callback||!callback->signal)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&fence->lock);
	if(fence->state.complete)r=EALREADY;
	else{
		for(display_fence_callback*at=fence->callbacks;at;at=at->next)if(at==callback)r=EALREADY;
		if(!r)callback->next=fence->callbacks,fence->callbacks=callback;
	}
	spinlock_unlock_irqrestore(&fence->lock,flags);
	return r;
}

void display_fence_set_producer(display_fence*fence,gfx2d_queue*queue,
	uint64_t sequence){
	uintn_t flags;
	if(!fence||!queue||!sequence)return;
	flags=spinlock_lock_irqsave(&fence->lock);
	if(!fence->producer_queue){
		fence->producer_queue=queue;
		fence->producer_sequence=sequence;
	}
	spinlock_unlock_irqrestore(&fence->lock,flags);
}

bool display_fence_covers_writer(display_fence*fence,gfx2d_queue*queue,
	uint64_t sequence){
	uintn_t flags;
	bool covered;
	if(!fence||!queue||!sequence)return false;
	flags=spinlock_lock_irqsave(&fence->lock);
	covered=fence->producer_queue==queue&&fence->producer_sequence>=sequence;
	spinlock_unlock_irqrestore(&fence->lock,flags);
	return covered;
}

int display_fence_signal(display_fence*fence,const display_fence_state*state){
	display_fence_callback*callbacks;
	if(!fence||!state||state->error<0)return EINVAL;
	display_fence_get(fence);
	uintn_t flags=spinlock_lock_irqsave(&fence->lock);
	if(fence->state.complete){
		spinlock_unlock_irqrestore(&fence->lock,flags);
		display_fence_put(fence);
		return EALREADY;
	}
	fence->state=*state,fence->state.complete=true;
	if(!fence->state.timestamp_ns)fence->state.timestamp_ns=display_frame_now_ns();
	callbacks=fence->callbacks,fence->callbacks=NULL;
	spinlock_unlock_irqrestore(&fence->lock,flags);
	complete_all(&fence->changed);
	while(callbacks){
		display_fence_callback*callback=callbacks;
		callbacks=callback->next,callback->next=NULL;
		callback->signal(callback);
	}
	display_fence_put(fence);
	return 0;
}

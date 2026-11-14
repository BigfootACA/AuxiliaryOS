/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<kernel/dma/fence.h>
#include<kernel/time/timer.h>

static uint64_t next_context=1;

uint64_t dma_fence_context_alloc(unsigned count){
	return __atomic_fetch_add(&next_context,count,__ATOMIC_RELAXED);
}

void dma_fence_init(dma_fence*f,const dma_fence_ops*ops,spinlock*lock,uint64_t context,uint64_t seqno){
	*f=(dma_fence){.lock=lock,.ops=ops,.context=context,.seqno=seqno,.refs=1};
}

dma_fence*dma_fence_get(dma_fence*f){
	if(f)__atomic_add_fetch(&f->refs,1,__ATOMIC_RELAXED);
	return f;
}

void dma_fence_put(dma_fence*f){
	if(!f||__atomic_sub_fetch(&f->refs,1,__ATOMIC_ACQ_REL))return;
	if(f->ops->release)f->ops->release(f);
	else free(f);
}

int dma_fence_get_status(dma_fence*f){
	uintn_t flags=spinlock_lock_irqsave(f->lock);
	int status=f->signaled?(f->error?:1):0;
	spinlock_unlock_irqrestore(f->lock,flags);
	return status;
}

bool dma_fence_is_signaled(dma_fence*f){return dma_fence_get_status(f)!=0;}

int dma_fence_set_error(dma_fence*f,int error){
	if(!f||error>=0||error< -4095)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(f->lock);
	int r=f->signaled?EALREADY:0;
	if(!r)f->error=error;
	spinlock_unlock_irqrestore(f->lock,flags);
	return r;
}

int dma_fence_signal(dma_fence*f){
	if(!f)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(f->lock);
	int r=f->signaled?EALREADY:0;
	if(!r){
		timespec now={0};
		kernel_clock_gettime(CLOCK_MONOTONIC,&now);
		f->timestamp_ns=(uint64_t)now.tv_sec*1000000000ULL+now.tv_nsec;
		f->signaled=true;
		while(f->callbacks){
			dma_fence_cb*cb=f->callbacks;
			f->callbacks=cb->next,cb->next=NULL;
			cb->func(f,cb);
		}
	}
	spinlock_unlock_irqrestore(f->lock,flags);
	return r;
}

int dma_fence_add_callback(dma_fence*f,dma_fence_cb*cb,dma_fence_func_t func){
	if(!f||!cb||!func)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(f->lock);
	int r=f->signaled?ENOENT:0;
	for(dma_fence_cb*at=f->callbacks;!r&&at;at=at->next)if(at==cb)r=EALREADY;
	if(!r){cb->func=func;cb->next=f->callbacks;f->callbacks=cb;}
	spinlock_unlock_irqrestore(f->lock,flags);
	return r;
}

bool dma_fence_remove_callback(dma_fence*f,dma_fence_cb*cb){
	if(!f||!cb)return false;
	uintn_t flags=spinlock_lock_irqsave(f->lock);
	dma_fence_cb**at=&f->callbacks;
	while(*at&&*at!=cb)at=&(*at)->next;
	bool found=*at!=NULL;
	if(found)*at=cb->next,cb->next=NULL;
	spinlock_unlock_irqrestore(f->lock,flags);
	return found;
}

void dma_fence_set_deadline(dma_fence*f,uint64_t deadline_ns){
	uintn_t flags=spinlock_lock_irqsave(f->lock);
	if(!f->signaled&&f->ops->set_deadline)f->ops->set_deadline(f,deadline_ns);
	spinlock_unlock_irqrestore(f->lock,flags);
}

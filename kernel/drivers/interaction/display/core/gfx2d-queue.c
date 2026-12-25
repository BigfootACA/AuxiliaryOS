/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/wait-event.h>
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/interaction/display/display-present.h>

typedef struct gfx2d_fence_wait{
	struct gfx2d_fence_wait*next;
	display_fence*fence;
	uint64_t sequence;
}gfx2d_fence_wait;

typedef struct gfx2d_job gfx2d_job;
struct gfx2d_job{
	gfx2d_job*next;
	gfx2d_queue*acquire;
	uint64_t point,seq;
	size_t count;
	gfx2d_op ops[];
};

struct gfx2d_queue{
	spinlock lock;
	mutex submit_lock;
	wait_queue wait;
	workqueue*wq;
	work_struct work;
	gfx2d_job*head,*tail;
	/* failed to failed_last ended with failed_error; the last is open until a submission is told */
	uint64_t submitted,signalled,failed,failed_last;
	uint64_t hardware,software;
	int error,failed_error;
	unsigned pending,refs;
	bool closing;
	gfx2d_fence_wait*fences;
	unsigned fence_count;
};

static int gfx2d_sequence_error(const gfx2d_queue*q,uint64_t sequence){
	return q->failed&&sequence>=q->failed&&sequence<=q->failed_last?q->failed_error:0;
}

int gfx2d_queue_fence(gfx2d_queue*q,uint64_t sequence,display_fence**out){
	if(!q||!sequence||!out)return EINVAL;
	gfx2d_fence_wait*wait=zalloc(sizeof(*wait));
	display_fence*fence=display_fence_create();
	if(!wait||!fence){free(wait);display_fence_put(fence);return ENOMEM;}
	int r=0,error=0;
	bool ready=false;
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	if(q->closing)r=ESHUTDOWN;
	else if(sequence>q->submitted)r=EINVAL;
	else if(sequence<=q->signalled){
		ready=true,error=gfx2d_sequence_error(q,sequence);
	}else if(q->fence_count>=64)r=ENOSPC;
	else{
		wait->fence=fence,wait->sequence=sequence,wait->next=q->fences;
		q->fences=wait,q->fence_count++;
		display_fence_get(fence);
	}
	spinlock_unlock_irqrestore(&q->lock,flags);
	if(r){free(wait);display_fence_put(fence);return r;}
	if(ready){
		display_fence_state state={.error=error};
		(void)display_fence_signal(fence,&state);
		free(wait);
	}
	display_fence_set_producer(fence,q,sequence);
	*out=fence;
	return 0;
}

gfx2d_queue*gfx2d_queue_get(gfx2d_queue*q){
	if(q)__atomic_add_fetch(&q->refs,1U,__ATOMIC_RELAXED);
	return q;
}

void gfx2d_queue_put(gfx2d_queue*q){
	if(q&&!__atomic_sub_fetch(&q->refs,1U,__ATOMIC_ACQ_REL))free(q);
}

int gfx2d_wait(gfx2d_queue*q,uint64_t seq,int timeout){
	uintn_t flags;
	int r=0;
	if(!q||timeout< -1)return EINVAL;
	if(seq>__atomic_load_n(&q->submitted,__ATOMIC_ACQUIRE))return EINVAL;
	if(__atomic_load_n(&q->signalled,__ATOMIC_ACQUIRE)<seq){
		if(!timeout)return ETIMEDOUT;
		r=wait_event_timeout(&q->wait,
			__atomic_load_n(&q->signalled,__ATOMIC_ACQUIRE)>=seq||
			__atomic_load_n(&q->closing,__ATOMIC_ACQUIRE),timeout<0?0:timeout);
	}
	if(r)return r;
	flags=spinlock_lock_irqsave(&q->lock);
	if(!(r=gfx2d_sequence_error(q,seq))&&q->closing&&q->signalled<seq)r=q->error?:ESHUTDOWN;
	spinlock_unlock_irqrestore(&q->lock,flags);
	return r;
}

static void gfx2d_run(work_struct*work){
	gfx2d_queue*q=container_of(work,gfx2d_queue,work);
	for(;;){
		gfx2d_job*job;
		uintn_t flags=spinlock_lock_irqsave(&q->lock);
		int r=q->error;
		job=q->head;
		if(job){
			q->head=job->next;
			if(!q->head)q->tail=NULL;
		}
		spinlock_unlock_irqrestore(&q->lock,flags);
		if(!job)return;
		if(!r&&job->acquire)do{
			r=gfx2d_wait(job->acquire,job->point,-1);
		}while(r==EINTR);
		if(!r){
			uint64_t hardware=0,software=0;
			r=gfx2d_execute_batch(job->ops,job->count,&hardware,&software);
			__atomic_add_fetch(&q->hardware,hardware,__ATOMIC_RELAXED);
			__atomic_add_fetch(&q->software,software,__ATOMIC_RELAXED);
		}
		for(size_t i=0;i<job->count;i++){
			gfx_bo_write_complete(job->ops[i].dst,q,job->seq);
			gfx_bo_put(job->ops[i].src);
			gfx_bo_put(job->ops[i].dst);
		}
		gfx2d_queue_put(job->acquire);
		flags=spinlock_lock_irqsave(&q->lock);
		if(r&&(!q->failed||q->failed_last!=UINT64_MAX)){
			q->failed=job->seq,q->failed_last=UINT64_MAX;
			q->error=q->failed_error=r;
		}
		q->pending--;
		__atomic_store_n(&q->signalled,job->seq,__ATOMIC_RELEASE);
		gfx2d_fence_wait*finished=NULL;
		for(gfx2d_fence_wait**at=&q->fences;*at;){
			gfx2d_fence_wait*wait=*at;
			if(wait->sequence>job->seq){at=&wait->next;continue;}
			*at=wait->next,wait->next=finished,finished=wait,q->fence_count--;
		}
		spinlock_unlock_irqrestore(&q->lock,flags);
		while(finished){
			gfx2d_fence_wait*wait=finished;
			finished=wait->next;
			display_fence_state state={.error=r};
			(void)display_fence_signal(wait->fence,&state);
			display_fence_put(wait->fence);
			free(wait);
		}
		(void)wait_queue_wake_all(&q->wait);
		free(job);
	}
}

gfx2d_queue*gfx2d_queue_create(void){
	gfx2d_queue*q=zalloc(sizeof(*q));
	if(!q)return NULL;
	spinlock_init(&q->lock);
	mutex_init(&q->submit_lock,"gfx2d-submit");
	q->wait=wait_queue_initiator("gfx2d");
	q->refs=1;
	INIT_WORK(&q->work,gfx2d_run);
	return q;
}

void gfx2d_queue_stats(gfx2d_queue*q,uint64_t*hardware,uint64_t*software){
	*hardware=q?__atomic_load_n(&q->hardware,__ATOMIC_RELAXED):0;
	*software=q?__atomic_load_n(&q->software,__ATOMIC_RELAXED):0;
}

void gfx2d_queue_cancel(gfx2d_queue*q){
	uintn_t flags;
	if(!q)return;
	flags=spinlock_lock_irqsave(&q->lock);
	__atomic_store_n(&q->closing,true,__ATOMIC_RELEASE);
	if(!q->error)q->error=ESHUTDOWN;
	spinlock_unlock_irqrestore(&q->lock,flags);
	wait_queue_wake_all(&q->wait);
}

void gfx2d_queue_destroy(gfx2d_queue*q){
	if(!q)return;
	(void)mutex_lock_uninterruptible(&q->submit_lock);
	gfx2d_queue_cancel(q);
	mutex_unlock(&q->submit_lock);
	destroy_workqueue(q->wq);
	gfx2d_queue_put(q);
}

int gfx2d_submit(gfx2d_queue*q,const gfx2d_op*ops,size_t count,
	gfx2d_queue*acquire,uint64_t point,uint64_t*release){
	gfx2d_job*job;
	uintn_t flags;
	size_t reserved=0;
	gfx2d_write_reservation*old_reservations=NULL;
	bool acquire_ref=false;
	int r=0;
	if(!q||!ops||!count||count>GFX2D_MAX_OPS||!release||(!acquire&&point))return EINVAL;
	/* Only already submitted points are legal, so dependency cycles cannot form. */
	if(acquire&&point>__atomic_load_n(&acquire->submitted,__ATOMIC_ACQUIRE))return EINVAL;
	if(!(job=malloc(sizeof(*job)+count*sizeof(*ops))))return ENOMEM;
	if(!(old_reservations=calloc(count,sizeof(*old_reservations)))){
		free(job);
		return ENOMEM;
	}
	*job=(gfx2d_job){.count=count,.acquire=acquire,.point=point};
	memcpy(job->ops,ops,count*sizeof(*ops));
	for(size_t i=0;i<count;i++){
		gfx_bo_get(job->ops[i].src);
		gfx_bo_get(job->ops[i].dst);
	}
	for(size_t i=0;i<count;i++)if((r=gfx2d_validate(&job->ops[i])))goto fail;
	(void)mutex_lock_uninterruptible(&q->submit_lock);
	flags=spinlock_lock_irqsave(&q->lock);
	if(q->closing)r=ESHUTDOWN;
	else if(q->error){
		r=q->error;
		/* The submitter now knows that its picture is incomplete, and can start over. */
		if(!q->pending)q->failed_last=q->submitted,q->error=0;
	}else if(q->submitted==UINT64_MAX)r=EOVERFLOW;
	else if(q->pending>=64)r=EBUSY;
	if(r)goto unlock;
	if(!q->wq){
		spinlock_unlock_irqrestore(&q->lock,flags);
		q->wq=alloc_ordered_workqueue("gfx2d",0);
		if(!q->wq)r=errno?:ENOMEM;
		flags=spinlock_lock_irqsave(&q->lock);
		if(r)goto unlock;
	}
	if(acquire){
		__atomic_add_fetch(&acquire->refs,1U,__ATOMIC_RELAXED);
		acquire_ref=true;
	}
	job->seq=q->submitted+1;
	for(size_t i=0;i<count;i++){
		gfx_bo_write_snapshot(job->ops[i].dst,&old_reservations[i]);
		r=gfx_bo_write_reserve(job->ops[i].dst,q,job->seq);
		if(r)goto unlock;
		reserved++;
	}
	if(q->tail)q->tail->next=job;
	else q->head=job;
	q->tail=job;
	q->pending++;
	*release=job->seq;
	__atomic_store_n(&q->submitted,job->seq,__ATOMIC_RELEASE);
	(void)queue_work(q->wq,&q->work);
unlock:
	spinlock_unlock_irqrestore(&q->lock,flags);
	mutex_unlock(&q->submit_lock);
	if(r){
		for(size_t i=reserved;i>0;i--)
			gfx_bo_write_restore_if(job->ops[i-1].dst,q,job->seq,
				&old_reservations[i-1]);
		goto fail;
	}
	free(old_reservations);
	old_reservations=NULL;
	return 0;
fail:
	free(old_reservations);
	if(acquire_ref)gfx2d_queue_put(acquire);
	for(size_t i=0;i<count;i++){
		gfx_bo_put(job->ops[i].src);
		gfx_bo_put(job->ops[i].dst);
	}
	free(job);
	return r;
}

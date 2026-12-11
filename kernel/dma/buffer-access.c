/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<kernel/dma/buffer-access.h>
#include<kernel/dma/sync-file.h>
#include<kernel/security/security.h>
#include<kernel/time/timer.h>
#include"buffer-private.h"

typedef struct access_fence{
	dma_fence base;
	spinlock lock;
}access_fence;

struct dma_buf_access{
	dma_buf_attachment*attachment;
	dma_buf_access*next;
	dma_buf_access_ops ops;
	void*work;
	file*acquire;
	dma_fence*fence;
	dma_fence*read_from;
	uint64_t deadline;
	int result,abort_error;
	bool write,active,done;
};

static const char*fence_name(dma_fence*f){(void)f;return "dma-buf";}
static void fence_free(dma_fence*f){free(container_of(f,access_fence,base));}
static const dma_fence_ops access_fence_ops={
	.get_driver_name=fence_name,.get_timeline_name=fence_name,.release=fence_free,
};

int dma_buf_access_new(dma_buf_attachment*a,bool write,file*acquire,uint64_t deadline,
	const dma_buf_access_ops*ops,void*work,dma_buf_access**out){
	if(!a||!ops||!ops->start||!ops->reset||!out)return EINVAL;
	if(write?a->dir==DMA_TO_DEVICE:a->dir==DMA_FROM_DEVICE)return EACCES;
	if(acquire){
		if(!sync_file_is_file(acquire))return EINVAL;
		int r=security_file_receive(acquire);
		if(r)return r;
	}
	dma_buf_access*j=zalloc(sizeof(*j));
	access_fence*f=zalloc(sizeof(*f));
	if(!j||!f){free(j);free(f);return ENOMEM;}
	spinlock_init(&f->lock);
	dma_fence_init(&f->base,&access_fence_ops,&f->lock,dma_fence_context_alloc(1),1);
	dma_buf*b=a->buf;
	mutex_lock_uninterruptible(&b->lock);
	if(b->quarantined||a->owner_dead){
		int r=b->quarantined?EIO:ESHUTDOWN;
		mutex_unlock(&b->lock);
		dma_fence_put(&f->base);
		free(j);
		return r;
	}
	*j=(dma_buf_access){.attachment=a,.ops=*ops,.work=work,.acquire=file_ref(acquire),
		.fence=&f->base,.deadline=deadline,.write=write};
	if(write){
		dma_fence*previous=b->last_writer;
		b->last_writer=dma_fence_get(j->fence);
		dma_fence_put(previous);
	}else j->read_from=dma_fence_get(b->last_writer);
	dma_buf_access**tail=&b->accesses;
	while(*tail)tail=&(*tail)->next;
	*tail=j;
	a->refs++;
	mutex_unlock(&b->lock);
	*out=j;
	return 0;
}

file*dma_buf_access_export(dma_buf_access*j){return sync_file_create(j->fence);}

static void finish(dma_buf_access*j,int error){
	dma_buf*b=j->attachment->buf;
	dma_buf_access**link=&b->accesses;
	while(*link!=j)link=&(*link)->next;
	*link=j->next;
	j->active=false;
	j->done=true;
	j->result=error;
	if(error)dma_fence_set_error(j->fence,-error);
	dma_fence_signal(j->fence);
}

static int cancel(dma_buf_access*j,int error){
	if(j->done)return EALREADY;
	if(!j->abort_error)j->abort_error=error;
	if(j->active&&j->ops.reset(j->work)){
		__atomic_store_n(&j->attachment->buf->quarantined,true,__ATOMIC_RELEASE);
		if(!j->ops.isolate||j->ops.isolate(j->work))return EBUSY;
	}
	finish(j,j->abort_error);
	return 0;
}

static bool expired(uint64_t deadline){
	if(!deadline)return false;
	timespec now;
	kernel_clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000000000ULL+now.tv_nsec>=deadline;
}

int dma_buf_access_try_start(dma_buf_access*j){
	dma_buf*b=j->attachment->buf;
	int r=0;
	mutex_lock_uninterruptible(&b->lock);
	if(j->done){r=j->result;goto out;}
	if(j->abort_error||expired(j->deadline)){
		r=cancel(j,j->abort_error?:ETIMEDOUT);
		if(!r)r=j->result;
		goto out;
	}
	if(j->active)goto out;
	if(b->quarantined){r=EIO;goto fail;}
	if(j->acquire){
		int status=sync_file_status(j->acquire);
		if(!status){r=EAGAIN;goto out;}
		if(status<0){r=-status;goto fail;}
	}
	if(b->cpu_owner){r=EAGAIN;goto out;}
	for(dma_buf_access*p=b->accesses;p!=j;p=p->next)
		if(j->write||p->write){r=EAGAIN;goto out;}
	if(j->read_from){
		int status=dma_fence_get_status(j->read_from);
		if(status<0){r=-status;goto fail;}
	}
	r=j->ops.start(j->work,j->attachment->mapping);
	if(!r){j->active=true;goto out;}
fail:
	finish(j,r);
out:
	mutex_unlock(&b->lock);
	return r;
}

int dma_buf_access_complete(dma_buf_access*j,int error){
	if(error<0||error>4095)return EINVAL;
	dma_buf*b=j->attachment->buf;
	mutex_lock_uninterruptible(&b->lock);
	int r=j->done?EALREADY:!j->active?EINVAL:0;
	if(!r)finish(j,j->abort_error?:
		(expired(j->deadline)?ETIMEDOUT:error));
	mutex_unlock(&b->lock);
	return r;
}

int dma_buf_access_cancel(dma_buf_access*j,int error){
	if(error<=0||error>4095)return EINVAL;
	dma_buf*b=j->attachment->buf;
	mutex_lock_uninterruptible(&b->lock);
	int r=cancel(j,error);
	mutex_unlock(&b->lock);
	return r;
}

void dma_buf_access_owner_dead(dma_buf_attachment*a){
	dma_buf*b=a->buf;
	mutex_lock_uninterruptible(&b->lock);
	a->owner_dead=true;
	for(dma_buf_access*j=b->accesses,*next;j;j=next){
		next=j->next;
		if(j->attachment==a)(void)cancel(j,ECANCELED);
	}
	mutex_unlock(&b->lock);
}

int dma_buf_access_put(dma_buf_access*j){
	if(!j)return 0;
	int r=dma_buf_access_cancel(j,ECANCELED);
	if(r&&r!=EALREADY)return r;
	file_unref(j->acquire);
	dma_fence_put(j->fence);
	dma_fence_put(j->read_from);
	dma_buf_detach(j->attachment);
	free(j);
	return 0;
}

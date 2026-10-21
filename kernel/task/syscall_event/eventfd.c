/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * eventfd: a 64 bit counter. A write adds to it, blocking while that would
 * reach the largest value; a read takes all of it, or one with
 * EFD_SEMAPHORE, blocking while it is 0.
 */
#include"event-private.h"

#define EFD_SEMAPHORE 1
#define EVENTFD_MAX UINT64_C(0xfffffffffffffffe)

typedef struct eventfd{
	spinlock lock;
	uint64_t count;
	bool semaphore;
	wait_queue wq;
}eventfd;

static int eventfd_close(file*fo){
	free(fo->private);
	fo->private=NULL;
	return 0;
}

static int eventfd_read(file*fo,void*buff,size_t len,size_t*reads){
	eventfd*e=fo->private;
	uint64_t value;
	int r=0;
	if(len<sizeof(value))return EINVAL;
	spinlock_lock(&e->lock);
	while(!e->count){
		if(has_bit(fo->flags,FILE_NONBLOCK))r=EAGAIN;
		else r=wait_queue_wait_guarded(&e->wq,&e->lock);
		if(r)break;
	}
	if(!r){
		value=e->semaphore?1:e->count;
		e->count-=value;
	}
	spinlock_unlock(&e->lock);
	if(r)return r;
	// room for writers, which may be waiting for it
	wait_queue_wake_all(&e->wq);
	memcpy(buff,&value,sizeof(value));
	*reads=sizeof(value);
	return 0;
}

static int eventfd_write(file*fo,const void*buff,size_t len,size_t*writes){
	eventfd*e=fo->private;
	uint64_t value;
	int r=0;
	if(len<sizeof(value))return EINVAL;
	memcpy(&value,buff,sizeof(value));
	if(value==UINT64_MAX)return EINVAL;
	spinlock_lock(&e->lock);
	while(EVENTFD_MAX-e->count<value){
		if(has_bit(fo->flags,FILE_NONBLOCK))r=EAGAIN;
		else r=wait_queue_wait_guarded(&e->wq,&e->lock);
		if(r)break;
	}
	if(!r)e->count+=value;
	spinlock_unlock(&e->lock);
	if(r)return r;
	wait_queue_wake_all(&e->wq);
	*writes=sizeof(value);
	return 0;
}

static uint32_t eventfd_poll(file*fo,poll_table*table){
	eventfd*e=fo->private;
	uint32_t mask=0;
	poll_wait_key(fo,&e->wq,table,POLLIN|POLLRDNORM|POLLOUT|POLLWRNORM);
	spinlock_lock(&e->lock);
	if(e->count)mask|=POLLIN|POLLRDNORM;
	if(e->count<EVENTFD_MAX)mask|=POLLOUT|POLLWRNORM;
	spinlock_unlock(&e->lock);
	return mask;
}

static const file_operations eventfd_ops={
	.close=eventfd_close,
	.read=eventfd_read,
	.write=eventfd_write,
	.poll=eventfd_poll,
};

static intn_t sys_eventfd2(uintn_t initval,uintn_t flags,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	eventfd*e;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(flags&~(uintn_t)(EFD_SEMAPHORE|O_NONBLOCK|O_CLOEXEC))return -EINVAL;
	if(!(e=zalloc(sizeof(*e))))return -ENOMEM;
	e->lock=(spinlock)spinlock_initiator;
	e->wq=wait_queue_initiator("eventfd");
	e->count=(uint32_t)initval;
	e->semaphore=flags&EFD_SEMAPHORE;
	return event_publish(&eventfd_ops,e,"anon_inode:[eventfd]",flags);
}

REGISTER_SYSCALL(eventfd2,SYS_eventfd2,"eventfd2",sys_eventfd2);

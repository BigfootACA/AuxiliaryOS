/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * eventfd: a 64 bit counter. A write adds to it, blocking while that would
 * reach the largest value; a read takes all of it, or one with
 * EFD_SEMAPHORE, blocking while it is 0.
 */
#include"event-private.h"
#include<kernel/task/eventfd.h>
#include<kernel/task/task-api.h>

#define EFD_SEMAPHORE 1
#define EVENTFD_MAX UINT64_C(0xfffffffffffffffe)
#define EVENTFD_MAX_LISTENERS 64U

typedef struct eventfd{
	spinlock lock;
	uint64_t count;
	bool semaphore;
	wait_queue wq;
	eventfd_listener*listeners;
}eventfd;

static void notify_listeners(eventfd*e){
	eventfd_listener*callbacks[EVENTFD_MAX_LISTENERS];
	unsigned count=0;
	uintn_t flags=spinlock_lock_irqsave(&e->lock);
	for(eventfd_listener*l=e->listeners;l;l=l->next){
		__atomic_add_fetch(&l->users,1,__ATOMIC_RELAXED);
		callbacks[count++]=l;
	}
	spinlock_unlock_irqrestore(&e->lock,flags);
	for(unsigned i=0;i<count;i++){
		callbacks[i]->notify(callbacks[i]->data);
		__atomic_sub_fetch(&callbacks[i]->users,1,__ATOMIC_RELEASE);
	}
}

static int eventfd_close(file*fo){
	free(fo->private);
	fo->private=NULL;
	return 0;
}

static int eventfd_read(
	file*fo,void*buff,size_t len,size_t*reads,off_t*pos
){
	eventfd*e=fo->private;
	uint64_t value;
	int r=0;
	(void)pos;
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
	if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
	if(r)return r;
	// room for writers, which may be waiting for it
	wait_queue_wake_all(&e->wq);
	memcpy(buff,&value,sizeof(value));
	*reads=sizeof(value);
	return 0;
}

static int eventfd_write(
	file*fo,const void*buff,size_t len,size_t*writes,off_t*pos
){
	eventfd*e=fo->private;
	uint64_t value;
	int r=0;
	(void)pos;
	if(len<sizeof(value))return EINVAL;
	memcpy(&value,buff,sizeof(value));
	if(value==UINT64_MAX)return EINVAL;
	spinlock_lock(&e->lock);
	while(EVENTFD_MAX-e->count<value){
		if(has_bit(fo->flags,FILE_NONBLOCK))r=EAGAIN;
		else r=wait_queue_wait_guarded(&e->wq,&e->lock);
		if(r)break;
	}
	if(!r){
		e->count+=value;
		spinlock_unlock(&e->lock);
		if(value)notify_listeners(e);
	}else spinlock_unlock(&e->lock);
	if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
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

bool eventfd_is_file(const file*fo){return fo&&fo->ops==&eventfd_ops;}

file*eventfd_file_new(uint64_t initial){
	if(initial>EVENTFD_MAX)EPRET(EINVAL);
	eventfd*e=zalloc(sizeof(*e));
	file*fo=file_new();
	if(!e||!fo){free(e);file_unref(fo);EPRET(ENOMEM);}
	e->lock=(spinlock)spinlock_initiator;
	e->wq=wait_queue_initiator("eventfd");
	e->count=initial;
	fo->private=e;
	fo->ops=&eventfd_ops;
	fo->flags=FILE_RW;
	strlcpy(fo->name,"anon_inode:[eventfd]",sizeof(fo->name));
	return fo;
}

int eventfd_subscribe(file*fo,eventfd_listener*listener){
	if(!eventfd_is_file(fo)||!listener||!listener->notify)return EINVAL;
	eventfd*e=fo->private;
	uintn_t flags=spinlock_lock_irqsave(&e->lock);
	int result=0;
	unsigned count=0;
	bool wake=false;
	for(eventfd_listener*l=e->listeners;l;l=l->next)count++;
	if(listener->attached)result=EBUSY;
	else if(count>=EVENTFD_MAX_LISTENERS)result=ENOSPC;
	else{
		listener->users=0;
		listener->next=e->listeners;
		e->listeners=listener;
		listener->attached=true;
		if(e->count){
			__atomic_add_fetch(&listener->users,1,__ATOMIC_RELAXED);
			wake=true;
		}
	}
	spinlock_unlock_irqrestore(&e->lock,flags);
	if(wake){
		listener->notify(listener->data);
		__atomic_sub_fetch(&listener->users,1,__ATOMIC_RELEASE);
	}
	return result;
}

void eventfd_unsubscribe(file*fo,eventfd_listener*listener){
	if(!eventfd_is_file(fo)||!listener)return;
	eventfd*e=fo->private;
	uintn_t flags=spinlock_lock_irqsave(&e->lock);
	eventfd_listener**link=&e->listeners;
	while(*link&&*link!=listener)link=&(*link)->next;
	if(*link){*link=listener->next;listener->attached=false;listener->next=NULL;}
	spinlock_unlock_irqrestore(&e->lock,flags);
	while(__atomic_load_n(&listener->users,__ATOMIC_ACQUIRE))task_yield();
}

int eventfd_take(file*fo,uint64_t*value){
	if(!eventfd_is_file(fo)||!value)return EINVAL;
	eventfd*e=fo->private;
	uintn_t flags=spinlock_lock_irqsave(&e->lock);
	int result=e->count?0:EAGAIN;
	if(!result){*value=e->count;e->count=0;}
	spinlock_unlock_irqrestore(&e->lock,flags);
	if(!result)wait_queue_wake_all(&e->wq);
	return result;
}

int eventfd_signal(file*fo,uint64_t value){
	if(!eventfd_is_file(fo)||value==UINT64_MAX)return EINVAL;
	eventfd*e=fo->private;
	uintn_t flags=spinlock_lock_irqsave(&e->lock);
	int result=EVENTFD_MAX-e->count<value?EAGAIN:0;
	if(!result){
		e->count+=value;
		spinlock_unlock_irqrestore(&e->lock,flags);
		if(value)notify_listeners(e);
	}else spinlock_unlock_irqrestore(&e->lock,flags);
	if(!result)wait_queue_wake_all(&e->wq);
	return result;
}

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

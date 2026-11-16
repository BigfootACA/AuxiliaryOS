/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/task/rwsem.h>
#include<kernel/task/task-api.h>
#include<kernel/core/kernel.h>
#include<errno.h>
#include<assert.h>

typedef struct rwsem_waiter{
	list node;
	wait_queue wait;
	bool writer,granted;
}rwsem_waiter;

void init_rwsem(struct rw_semaphore*sem){
	*sem=rwsem_initiator;
}

/* Ownership is reserved before wakeup, so queued waiters cannot be bypassed. */
static void grant_waiters(struct rw_semaphore*sem){
	while(!sem->writer&&sem->waiters.head){
		rwsem_waiter*w=container_of(sem->waiters.head,rwsem_waiter,node);
		if(w->writer&&sem->readers)break;
		list_queue_pop(&sem->waiters);
		if(w->writer)sem->writer=true;
		else sem->readers++;
		w->granted=true;
		wait_queue_wake_all(&w->wait);
	}
}

static int rwsem_trylock(struct rw_semaphore*sem,bool write){
	int r=EBUSY;
	if(!sem)return EINVAL;
	spinlock_lock(&sem->lock);
	if(!sem->writer&&!sem->waiters.head&&(!write||!sem->readers)){
		if(write)sem->writer=true;
		else sem->readers++;
		r=0;
	}
	spinlock_unlock(&sem->lock);
	return r;
}

int down_read_trylock(struct rw_semaphore*sem){return rwsem_trylock(sem,false);}
int down_write_trylock(struct rw_semaphore*sem){return rwsem_trylock(sem,true);}

static int rwsem_down(struct rw_semaphore*sem,bool write){
	rwsem_waiter waiter={.wait=wait_queue_initiator("rwsem"),.writer=write};
	int r=0;
	if(!sem)return EINVAL;
	might_sleep();
	spinlock_lock(&sem->lock);
	list_queue_push(&sem->waiters,&waiter.node);
	grant_waiters(sem);
	while(!waiter.granted){
		r=wait_queue_wait_guarded_uninterruptible(&waiter.wait,&sem->lock);
		if(r&&!waiter.granted){
			list_queue_remove(&sem->waiters,&waiter.node);
			grant_waiters(sem);
			break;
		}
		r=0;
	}
	spinlock_unlock(&sem->lock);
	return r;
}

int down_read(struct rw_semaphore*sem){return rwsem_down(sem,false);}
int down_write(struct rw_semaphore*sem){return rwsem_down(sem,true);}

void up_read(struct rw_semaphore*sem){
	spinlock_lock(&sem->lock);
	assert(sem->readers&&!sem->writer);
	sem->readers--;
	grant_waiters(sem);
	spinlock_unlock(&sem->lock);
}

void up_write(struct rw_semaphore*sem){
	spinlock_lock(&sem->lock);
	assert(sem->writer&&!sem->readers);
	sem->writer=false;
	grant_waiters(sem);
	spinlock_unlock(&sem->lock);
}

void downgrade_write(struct rw_semaphore*sem){
	spinlock_lock(&sem->lock);
	assert(sem->writer&&!sem->readers);
	sem->writer=false;
	sem->readers=1;
	grant_waiters(sem);
	spinlock_unlock(&sem->lock);
}

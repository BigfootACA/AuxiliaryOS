/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Sleepable synchronization primitives
 *
 */

#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<errno.h>
#include<list.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>

void mutex_init(mutex*m,const char*name){
	if(unlikely(!m))return;
	spinlock_init(&m->lock);
	m->wait=(wait_queue)wait_queue_initiator(name);
	m->held=false;
}

int mutex_trylock(mutex*m){
	int ret=EBUSY;
	if(unlikely(!m))return EINVAL;
	spinlock_lock(&m->lock);
	if(!m->held){
		m->held=true;
		ret=0;
	}
	spinlock_unlock(&m->lock);
	return ret;
}

int mutex_lock(mutex*m){
	int r;
	if(unlikely(!m))return EINVAL;
	spinlock_lock(&m->lock);
	while(m->held){
		r=wait_queue_wait_guarded(&m->wait,&m->lock);
		if(r){
			spinlock_unlock(&m->lock);
			return r;
		}
	}
	m->held=true;
	spinlock_unlock(&m->lock);
	return 0;
}

void mutex_unlock(mutex*m){
	if(unlikely(!m))return;
	spinlock_lock(&m->lock);
	if(m->held){
		m->held=false;
		wait_queue_wake_one(&m->wait);
	}
	spinlock_unlock(&m->lock);
}

bool mutex_is_locked(mutex*m){
	bool held;
	if(unlikely(!m))return false;
	spinlock_lock(&m->lock);
	held=m->held;
	spinlock_unlock(&m->lock);
	return held;
}

void completion_init(completion*c,const char*name){
	if(unlikely(!c))return;
	spinlock_init(&c->lock);
	c->wait=(wait_queue)wait_queue_initiator(name);
	c->done=0;
	c->all=false;
}

void completion_reinit(completion*c){
	if(unlikely(!c))return;
	spinlock_lock(&c->lock);
	c->done=0;
	c->all=false;
	spinlock_unlock(&c->lock);
}

void complete(completion*c){
	if(unlikely(!c))return;
	spinlock_lock(&c->lock);
	if(c->done!=UINT_MAX)c->done++;
	wait_queue_wake_one(&c->wait);
	spinlock_unlock(&c->lock);
}

void complete_all(completion*c){
	if(unlikely(!c))return;
	spinlock_lock(&c->lock);
	c->all=true;
	wait_queue_wake_all(&c->wait);
	spinlock_unlock(&c->lock);
}

static int completion_wait(completion*c){
	int r;
	if(unlikely(!c))return EINVAL;
	spinlock_lock(&c->lock);
	while(!c->all&&c->done==0){
		r=wait_queue_wait_guarded(&c->wait,&c->lock);
		if(r){
			spinlock_unlock(&c->lock);
			return r;
		}
	}
	if(!c->all)c->done--;
	spinlock_unlock(&c->lock);
	return 0;
}

int wait_for_completion(completion*c){
	return completion_wait(c);
}

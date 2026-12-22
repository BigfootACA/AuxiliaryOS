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
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/handoff.h>
#include<kernel/core/kernel.h>
#include<kernel/core/panic.h>
#include<kernel/time/timer.h>
#include<platform.h>

void mutex_init(mutex*m,const char*name){
	if(unlikely(!m))return;
	spinlock_init(&m->lock);
	m->wait=(wait_queue)wait_queue_initiator(name);
	m->held=false;
#ifdef CONFIG_DEBUG_MUTEX
	m->owner=NULL;
	m->owner_mismatch=false;
#endif
}

int mutex_trylock(mutex*m){
	int ret=EBUSY;
	if(unlikely(!m))return EINVAL;
	if(spinlock_trylock(&m->lock))return EBUSY;
	if(!m->held){
		m->held=true;
#ifdef CONFIG_DEBUG_MUTEX
		m->owner=task_current();
#endif
		ret=0;
	}
	spinlock_unlock(&m->lock);
	return ret;
}

int mutex_lock(mutex*m){
	int r;
	if(unlikely(!m))return EINVAL;
	might_sleep();
	spinlock_lock(&m->lock);
	while(m->held){
		r=wait_queue_wait_guarded(&m->wait,&m->lock);
		if(r){
			/*
			 * Given up on, maybe after an unlock picked this one to wake:
			 * the wake goes on to the next, which may be one that waits
			 * deaf to signals and would otherwise sleep with it free.
			 */
			if(!m->held)wait_queue_wake_one(&m->wait);
			spinlock_unlock(&m->lock);
			return r;
		}
	}
	m->held=true;
#ifdef CONFIG_DEBUG_MUTEX
	m->owner=task_current();
#endif
	spinlock_unlock(&m->lock);
	return 0;
}

int mutex_lock_timeout(mutex*m,uint64_t timeout_ms){
	int r;
	uint64_t deadline;
	if(unlikely(!m))return EINVAL;
	if(!timeout_ms||!timer_is_initialized()||!sched_is_enabled())return mutex_lock(m);
	deadline=timer_read_milliseconds()+timeout_ms;
	if(deadline<timeout_ms)deadline=UINT64_MAX;
	spinlock_lock(&m->lock);
	while(m->held){
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline){
			spinlock_unlock(&m->lock);
			return ETIMEDOUT;
		}
		r=wait_queue_wait_guarded_timeout(&m->wait,&m->lock,deadline-now);
		if(r){
			if(!m->held)wait_queue_wake_one(&m->wait);
			spinlock_unlock(&m->lock);
			return r;
		}
	}
	m->held=true;
	spinlock_unlock(&m->lock);
	return 0;
}

int mutex_lock_uninterruptible(mutex*m){
	int r;
	if(unlikely(!m))return EINVAL;
	might_sleep();
	spinlock_lock(&m->lock);
	while(m->held){
		// ENOTSUP before the scheduler runs: nobody else can hold it then for long
		if((r=wait_queue_wait_guarded_uninterruptible(&m->wait,&m->lock))){
			spinlock_unlock(&m->lock);
			task_yield();
			spinlock_lock(&m->lock);
		}
	}
	m->held=true;
#ifdef CONFIG_DEBUG_MUTEX
	m->owner=task_current();
#endif
	spinlock_unlock(&m->lock);
	return 0;
}

int mutex_lock_uninterruptible_timeout(mutex*m,uint64_t timeout_ms){
	int r;
	if(unlikely(!m))return EINVAL;
	if(!timeout_ms)return mutex_lock_uninterruptible(m);
	might_sleep();
	if(!timer_is_initialized()||!sched_is_enabled())return mutex_trylock(m);
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	if(deadline<timeout_ms)deadline=UINT64_MAX;
	spinlock_lock(&m->lock);
	while(m->held){
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline){
			spinlock_unlock(&m->lock);
			return ETIMEDOUT;
		}
		r=wait_queue_wait_guarded_uninterruptible_timeout(&m->wait,&m->lock,deadline-now);
		if(r){
			if(m->held){
				spinlock_unlock(&m->lock);
				if(r==ENOTSUP){
					task_yield();
					spinlock_lock(&m->lock);
					continue;
				}
				return r;
			}
			wait_queue_wake_one(&m->wait);
		}
	}
	m->held=true;
#ifdef CONFIG_DEBUG_MUTEX
	m->owner=task_current();
#endif
	spinlock_unlock(&m->lock);
	return 0;
}

int mutex_lock_handoff(mutex*m){
	if(unlikely(!m))return EINVAL;
	might_sleep();
	sched_handoff_checkpoint();
	spinlock_lock(&m->lock);
	while(m->held){
		int error=sched_handoff_wait(&m->wait,&m->lock,NULL,0);
		if(error){
			spinlock_unlock(&m->lock);
			return error;
		}
	}
	m->held=true;
#ifdef CONFIG_DEBUG_MUTEX
	m->owner=task_current();
#endif
	spinlock_unlock(&m->lock);
	return 0;
}

void mutex_unlock(mutex*m){
	if(unlikely(!m))return;
	spinlock_lock(&m->lock);
	if(m->held){
#ifdef CONFIG_DEBUG_MUTEX
		if(m->owner&&m->owner!=task_current())
			log_debug("mutex %s unlocked by task %p, owner %p",
				m->wait.name,task_current(),m->owner);
		m->owner_mismatch=m->owner&&m->owner!=task_current();
		m->owner=NULL;
#endif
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
	uintn_t flags;
	if(unlikely(!c))return;
	flags=spinlock_lock_irqsave(&c->lock);
	c->done=0;
	c->all=false;
	spinlock_unlock_irqrestore(&c->lock,flags);
}

void complete(completion*c){
	uintn_t flags;
	if(unlikely(!c))return;
	flags=spinlock_lock_irqsave(&c->lock);
	if(c->done!=UINT_MAX)c->done++;
	wait_queue_wake_one(&c->wait);
	spinlock_unlock_irqrestore(&c->lock,flags);
}

void complete_all(completion*c){
	uintn_t flags;
	if(unlikely(!c))return;
	flags=spinlock_lock_irqsave(&c->lock);
	c->all=true;
	wait_queue_wake_all(&c->wait);
	spinlock_unlock_irqrestore(&c->lock,flags);
}

typedef enum completion_wait_mode{
	COMPLETION_WAIT_NORMAL,
	COMPLETION_WAIT_INTERRUPTIBLE,
	COMPLETION_WAIT_KILLABLE,
	COMPLETION_WAIT_HANDOFF,
	COMPLETION_WAIT_UNINTERRUPTIBLE,
}completion_wait_mode;

static int completion_wait(completion*c,completion_wait_mode mode){
	int r;
	uintn_t flags;
	if(unlikely(!c))return EINVAL;
	might_sleep();
	flags=spinlock_lock_irqsave(&c->lock);
	while(!c->all&&c->done==0){
		if(mode==COMPLETION_WAIT_HANDOFF)r=sched_handoff_wait(&c->wait,&c->lock,&flags,0);
		else if(mode==COMPLETION_WAIT_KILLABLE)
			r=wait_queue_wait_guarded_irqsave_killable(&c->wait,&c->lock,&flags);
		else if(mode==COMPLETION_WAIT_INTERRUPTIBLE)
			r=wait_queue_wait_guarded_irqsave(&c->wait,&c->lock,&flags);
		else if(mode==COMPLETION_WAIT_UNINTERRUPTIBLE)
			r=wait_queue_wait_guarded_irqsave_uninterruptible(&c->wait,&c->lock,&flags);
		else r=wait_queue_wait_guarded_irqsave(&c->wait,&c->lock,&flags);
		if(r){
			/*
			 * A completion may have been published while the signal
			 * was observed; consume only the completion that is now
			 * available and leave the wake for another waiter.
			 */
			if(c->all||c->done){
				if(!c->all)c->done--;
				spinlock_unlock_irqrestore(&c->lock,flags);
				return 0;
			}
			spinlock_unlock_irqrestore(&c->lock,flags);
			return r;
		}
	}
	if(!c->all)c->done--;
	spinlock_unlock_irqrestore(&c->lock,flags);
	return 0;
}

int wait_for_completion(completion*c){
	return completion_wait(c,COMPLETION_WAIT_NORMAL);
}

int wait_for_completion_interruptible(completion*c){
	return completion_wait(c,COMPLETION_WAIT_INTERRUPTIBLE);
}

int wait_for_completion_killable(completion*c){
	return completion_wait(c,COMPLETION_WAIT_KILLABLE);
}

int wait_for_completion_uninterruptible(completion*c){
	return completion_wait(c,COMPLETION_WAIT_UNINTERRUPTIBLE);
}

int wait_for_completion_handoff(completion*c){
	if(!c)return EINVAL;
	sched_handoff_checkpoint();
	return completion_wait(c,COMPLETION_WAIT_HANDOFF);
}

/*
 * A prepared wait, not sched_handoff_wait(): looping on a timed
 * sched_handoff_wait() here starved the machine, while every wake of a
 * prepared wait, its deadline included, detaches the subscription, and the
 * wait yields to a freeze itself.
 */
int wait_for_completion_handoff_timeout(completion*c,uint64_t ms){
	uint64_t elapsed,start;
	uintn_t flags;
	int r;
	if(unlikely(!c||ms==0))return EINVAL;
	might_sleep();
	sched_handoff_checkpoint();
	flags=spinlock_lock_irqsave(&c->lock);
	if(c->all||c->done){
		if(!c->all)c->done--;
		spinlock_unlock_irqrestore(&c->lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&c->lock,flags);
	if(unlikely(!sched_is_enabled()||!timer_is_initialized()))return ENOTSUP;
	start=timer_read_milliseconds();
	for(;;){
		wait_queue_entry entry;
		wait_queue*queue=&c->wait;
		flags=spinlock_lock_irqsave(&c->lock);
		if(c->all||c->done){
			if(!c->all)c->done--;
			spinlock_unlock_irqrestore(&c->lock,flags);
			return 0;
		}
		elapsed=timer_read_milliseconds()-start;
		if(elapsed>=ms){
			spinlock_unlock_irqrestore(&c->lock,flags);
			return ETIMEDOUT;
		}
		r=wait_queue_prepare_many(&entry,&queue,1,ms-elapsed,true);
		spinlock_unlock_irqrestore(&c->lock,flags);
		if(r)return r;
		if((r=wait_queue_sleep_prepared()))return r;
	}
}

#ifdef CONFIG_FULL_SELFTEST
static bool sync_test_wait_unavailable;

void sync_test_set_wait_unavailable(bool unavailable){
	__atomic_store_n(&sync_test_wait_unavailable,unavailable,
		__ATOMIC_RELEASE);
}

static bool sync_timeout_wait_available(void){
	return !__atomic_load_n(&sync_test_wait_unavailable,__ATOMIC_ACQUIRE)&&
		sched_is_enabled()&&timer_is_initialized();
}
#else
static inline bool sync_timeout_wait_available(void){
	return sched_is_enabled()&&timer_is_initialized();
}
#endif

int wait_for_completion_uninterruptible_timeout(completion*c,uint64_t ms){
	uint64_t elapsed,start;
	uintn_t flags;
	int r;
	if(unlikely(!c||ms==0))return EINVAL;
	might_sleep();
	if(unlikely(!sched_is_enabled()||!timer_is_initialized()))return ENOTSUP;
	start=timer_read_milliseconds();
	for(;;){
		wait_queue_entry entry;
		flags=spinlock_lock_irqsave(&c->lock);
		if(c->all||c->done){
			if(!c->all)c->done--;
			spinlock_unlock_irqrestore(&c->lock,flags);
			return 0;
		}
		elapsed=timer_read_milliseconds()-start;
		if(elapsed>=ms){
			spinlock_unlock_irqrestore(&c->lock,flags);
			return ETIMEDOUT;
		}
		r=wait_queue_prepare_uninterruptible(&entry,&c->wait,ms-elapsed,true);
		spinlock_unlock_irqrestore(&c->lock,flags);
		if(r)return r;
		(void)wait_queue_sleep_prepared();
	}
}

int wait_for_completion_timeout(completion*c,uint64_t ms){
	uint64_t elapsed,start;
	uintn_t flags;
	int r;
	if(unlikely(!c||ms==0))return EINVAL;
	might_sleep();
	flags=spinlock_lock_irqsave(&c->lock);
	if(c->all||c->done){
		if(!c->all)c->done--;
		spinlock_unlock_irqrestore(&c->lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&c->lock,flags);
	if(unlikely(!sync_timeout_wait_available()))return ENOTSUP;
	start=timer_read_milliseconds();
	flags=spinlock_lock_irqsave(&c->lock);
	while(!c->all&&c->done==0){
		elapsed=timer_read_milliseconds()-start;
		if(elapsed>=ms){
			spinlock_unlock_irqrestore(&c->lock,flags);
			return ETIMEDOUT;
		}
		r=wait_queue_wait_guarded_irqsave_timeout(&c->wait,&c->lock,&flags,ms-elapsed);
		if(r){
			spinlock_unlock_irqrestore(&c->lock,flags);
			return r;
		}
	}
	if(!c->all)c->done--;
	spinlock_unlock_irqrestore(&c->lock,flags);
	return 0;
}

int wait_for_completion_cycle_timeout(completion*c,uint64_t ms){
	uint64_t frequency,ticks,start,now;
	uintn_t flags;
	if(unlikely(!c||ms==0))return EINVAL;
	if(!arch_panic_counter_get(&frequency)||!frequency)return ENOTSUP;
#if defined(__SIZEOF_INT128__)
	{
		uint128_t total=(uint128_t)ms*frequency;
		ticks=(uint64_t)((total+999U)/1000U);
	}
#else
	if(ms>UINT64_MAX/frequency)ticks=UINT64_MAX;
	else ticks=(ms*frequency+999U)/1000U;
#endif
	if(!ticks)ticks=1;
	flags=spinlock_lock_irqsave(&c->lock);
	if(c->all||c->done){
		if(!c->all)c->done--;
		spinlock_unlock_irqrestore(&c->lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&c->lock,flags);
	start=arch_panic_counter_read();
	for(;;){
		now=arch_panic_counter_read();
		if((uint64_t)(now-start)>=ticks)return ETIMEDOUT;
		flags=spinlock_lock_irqsave(&c->lock);
		if(c->all||c->done){
			if(!c->all)c->done--;
			spinlock_unlock_irqrestore(&c->lock,flags);
			return 0;
		}
		spinlock_unlock_irqrestore(&c->lock,flags);
		cpu_relax();
	}
}

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "perf"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/perf/perf.h>
#include <kernel/soc/cpu.h>
#include <kernel/core/irq.h>
#include <kernel/task/task.h>

#define PERF_MAX_PMUS (CPU_MAX_COUNT+8U)
#define PERF_TICK_MAX_OVERFLOWS (PERF_CPU_MAX_OVERFLOWS/SCHED_TICK_HZ)

/* Touched by its own CPU only, with interrupts off. */
static struct perf_throttle{
	unsigned overflows;
	perf_event *events;
}perf_throttles[CPU_MAX_COUNT];

static perf_pmu *perf_pmus[PERF_MAX_PMUS];
static unsigned perf_pmu_used;
static spinlock perf_registry_lock = spinlock_initiator;

int perf_pmu_register(perf_pmu *pmu){
	uintn_t lock_flags;
	unsigned i;
	if(unlikely(!pmu||!pmu->name[0]||!pmu->ops))RET(EINVAL);
	if(unlikely(!pmu->counter_count))RET(EINVAL);
	lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	if(unlikely(pmu->registered)){
		spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
		RET(EALREADY);
	}
	for(i=0;i<perf_pmu_used;i++)
		if(perf_pmus[i]==pmu||!strcmp(perf_pmus[i]->name,pmu->name)){
			spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
			RET(EEXIST);
		}
	if(unlikely(perf_pmu_used>=PERF_MAX_PMUS)){
		spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
		RET(ENOSPC);
	}
	spinlock_init(&pmu->lock);
	pmu->active_events=0;
	pmu->users=0;
	pmu->registered=true;
	perf_pmus[perf_pmu_used++]=pmu;
	spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
	log_info("registered PMU %s with %u counters",pmu->name,pmu->counter_count);
	return 0;
}

int perf_pmu_unregister(perf_pmu *pmu){
	uintn_t lock_flags;
	unsigned i;
	if(unlikely(!pmu))RET(EINVAL);
	lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	for(i=0;i<perf_pmu_used;i++)if(perf_pmus[i]==pmu){
		if(unlikely(pmu->active_events||pmu->users)){
			spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
			RET(EBUSY);
		}
		for(;i+1<perf_pmu_used;i++)perf_pmus[i]=perf_pmus[i+1];
		perf_pmus[--perf_pmu_used]=NULL;
		pmu->registered=false;
		spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
	RET(ENOENT);
}

perf_pmu *perf_pmu_default(void){
	perf_pmu *pmu=NULL;
	cpu*current=cpu_get_current();
	uintn_t lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	for(unsigned index=0;index<perf_pmu_used;index++){
		perf_pmu*candidate=perf_pmus[index];
		if(candidate->ops->supports_cpu&&
		   (!current||!candidate->ops->supports_cpu(candidate,current->index)))continue;
		pmu=candidate;
		break;
	}
	spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
	return pmu;
}

unsigned perf_pmu_count(void){
	unsigned n;
	uintn_t lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	n=perf_pmu_used;
	spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
	return n;
}

static int perf_attr_validate(const struct perf_event_attr *attr){
	const uint64_t supported_flags=PERF_ATTR_DISABLED|PERF_ATTR_EXCLUDE_USER|
		PERF_ATTR_EXCLUDE_KERNEL|PERF_ATTR_EXCLUDE_HV|PERF_ATTR_EXCLUDE_IDLE;
	size_t size;
	if(unlikely(!attr))RET(EINVAL);
	if(unlikely(attr->type>=PERF_TYPE_MAX))RET(EINVAL);
	size=attr->size?attr->size:sizeof(*attr);
	if(unlikely(size<PERF_ATTR_SIZE_VER0||size>sizeof(*attr)))RET(EINVAL);
	if(unlikely(attr->flags&~supported_flags))RET(EOPNOTSUPP);
	if(unlikely(attr->read_format))RET(EOPNOTSUPP);
	if(unlikely(attr->sample_type&~(PERF_SAMPLE_IP|PERF_SAMPLE_TID|PERF_SAMPLE_TIME)))RET(EOPNOTSUPP);
	/* A sample is taken when a period runs out; without one there is nothing to take. */
	if(unlikely(attr->sample_type&&!attr->sample_period))RET(EINVAL);
	if(unlikely(attr->type!=PERF_TYPE_HARDWARE&&attr->type!=PERF_TYPE_HW_CACHE&&attr->type!=PERF_TYPE_RAW))
		RET(EOPNOTSUPP);
	return 0;
}

static bool perf_event_on_cpu(const perf_event *event){
	cpu *current=cpu_get_current();
	/* An unplaced task event may be installed on whichever CPU schedules it. */
	return current&&(!event->added||current->index==event->cpu);
}

int perf_event_init(
	perf_event *event,const struct perf_event_attr *attr,perf_pmu *pmu
){
	int r;
	cpu *current;
	bool automatic=!pmu;
	size_t attr_size;
	if(unlikely(!event))RET(EINVAL);
	if((r=perf_attr_validate(attr))!=0)return r;
	if(!pmu)pmu=perf_pmu_default();
	if(unlikely(!pmu||!pmu->registered||!pmu->ops))RET(ENODEV);
	memzero(event,sizeof(*event));
	event->pmu=pmu;
	event->automatic_pmu=automatic;
	attr_size=attr->size?attr->size:sizeof(*attr);
	memcpy(&event->attr,attr,attr_size);
	if(!event->attr.size)event->attr.size=sizeof(*attr);
	event->config=event->attr.config;
	event->index=-1;
	event->period=event->attr.sample_period;
	current=cpu_get_current();
	event->cpu=current?current->index:0;
	if(pmu->ops->supports_cpu&&
	   (!current||!pmu->ops->supports_cpu(pmu,current->index)))RET(EXDEV);
	if(pmu->ops->event_init&&(r=pmu->ops->event_init(event))!=0)return r;
	return 0;
}

int perf_event_add(perf_event *event,unsigned flags){
	uintn_t lock_flags;
	cpu*current;
	int r;
	if(unlikely(!event||!event->pmu||!event->pmu->ops))RET(EINVAL);
	if(unlikely(!perf_event_on_cpu(event)))RET(EXDEV);
	if(unlikely(event->added))RET(EALREADY);
	current=cpu_get_current();
	if(event->automatic_pmu){
		perf_pmu*pmu=perf_pmu_default();
		if(!pmu)RET(ENODEV);
		if(pmu!=event->pmu||(current&&current->index!=event->cpu)){
			perf_pmu*previous=event->pmu;
			uint64_t config=event->config;
			uint32_t hw_flags=event->hw_flags;
			event->pmu=pmu;
			if(pmu->ops->event_init&&(r=pmu->ops->event_init(event))!=0){
				event->pmu=previous;
				event->config=config;
				event->hw_flags=hw_flags;
				return r;
			}
		}
	}
	if(event->pmu->ops->supports_cpu&&
	   (!current||!event->pmu->ops->supports_cpu(event->pmu,current->index)))RET(EXDEV);
	if(unlikely(event->pmu->ops->add==NULL))RET(EOPNOTSUPP);
	/* Hold a short PMU reference while the backend reserves hardware. This
	 * avoids taking registry_lock while holding the PMU's hardware lock. */
	lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	if(unlikely(!event->pmu->registered)){
		spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
		RET(ENODEV);
	}
	event->pmu->users++;
	spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
	r=event->pmu->ops->add(event,flags);
	lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	if(event->pmu->users)event->pmu->users--;
	if(unlikely(r==0&&event->pmu->registered)){
		event->added=true;
		event->pmu->active_events++;
	}else if(r==0){
		/* The PMU was unregistered while the backend was running. */
		r=ENODEV;
	}
	spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
	if(unlikely(r!=0)){
		if(event->index>=0&&event->pmu->ops->del)
			event->pmu->ops->del(event,flags);
		return r;
	}
	if(!(event->attr.flags&PERF_ATTR_DISABLED)){
		r=perf_event_start(event,flags);
		if(r){
			perf_event_del(event,flags);
			return r;
		}
	}
	return 0;
}

int perf_event_del(perf_event *event,unsigned flags){
	uintn_t lock_flags;
	if(unlikely(!event||!event->pmu||!event->added))RET(EINVAL);
	if(unlikely(!perf_event_on_cpu(event)))RET(EXDEV);
	if(event->enabled)perf_event_stop(event,flags);
	if(event->pmu->ops->del)event->pmu->ops->del(event,flags);
	event->added=false;
	event->index=-1;
	lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	if(event->pmu->active_events)event->pmu->active_events--;
	spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
	return 0;
}

int perf_event_start(perf_event *event,unsigned flags){
	if(unlikely(!event||!event->added))RET(EINVAL);
	if(unlikely(!perf_event_on_cpu(event)))RET(EXDEV);
	if(event->enabled)return 0;
	if(event->pmu->ops->start)event->pmu->ops->start(event,flags);
	event->enabled=true;
	return 0;
}

/*
 * Reserve the counter before enabling it, and only report it enabled once
 * the backend is running. A failed start leaves the event disabled and
 * releases the reservation.
 */
int perf_event_activate(perf_event*event,unsigned flags){
	int r;
	if(unlikely(!event))RET(EINVAL);
	if((r=perf_event_add(event,flags))!=0)return r;
	event->attr.flags&=~PERF_ATTR_DISABLED;
	if((r=perf_event_start(event,flags))!=0){
		event->attr.flags|=PERF_ATTR_DISABLED;
		perf_event_del(event,flags);
	}
	return r;
}

static struct perf_throttle *perf_throttle_get(void){
	cpu *current=cpu_get_current();
	return current&&current->index<CPU_MAX_COUNT?&perf_throttles[current->index]:NULL;
}

int perf_event_stop(perf_event *event,unsigned flags){
	struct perf_throttle *throttle;
	uintn_t irq_flags;
	if(unlikely(!event||!event->added))RET(EINVAL);
	if(unlikely(!perf_event_on_cpu(event)))RET(EXDEV);
	if(!event->enabled)return 0;
	/* An overflow in between could put the event back in the list. */
	irq_flags=irq_save();
	if(event->throttled&&(throttle=perf_throttle_get())){
		for(perf_event **at=&throttle->events;*at;at=&(*at)->throttle_next)if(*at==event){
			*at=event->throttle_next;
			break;
		}
		event->throttle_next=NULL;
		event->throttled=false;
	}
	if(event->pmu->ops->stop)event->pmu->ops->stop(event,flags);
	event->enabled=false;
	irq_restore(irq_flags);
	return 0;
}

void perf_tick(void){
	struct perf_throttle *throttle;
	perf_event *event;
	uintn_t irq_flags=irq_save();
	if((throttle=perf_throttle_get())){
		throttle->overflows=0;
		while(unlikely((event=throttle->events))){
			throttle->events=event->throttle_next;
			event->throttle_next=NULL;
			event->throttled=false;
			if(event->pmu->ops->start)event->pmu->ops->start(event,0);
		}
	}
	irq_restore(irq_flags);
}

uint64_t perf_event_read(perf_event *event){
	uint64_t value;
	if(unlikely(!event||!event->pmu||!event->added))return 0;
	if(unlikely(!perf_event_on_cpu(event)))return event->count;
	if(!event->pmu->ops->read)return event->count;
	value=event->pmu->ops->read(event);
	event->count=value;
	return value;
}

int perf_event_reset(perf_event *event){
	if(unlikely(!event))RET(EINVAL);
	if(unlikely(event->added&&!perf_event_on_cpu(event)))RET(EXDEV);
	event->count=0;
	event->last_count=0;
	event->overflow_count=0;
	if(event->added&&event->pmu&&event->pmu->ops->reset)
		event->pmu->ops->reset(event);
	return 0;
}

void perf_event_set_overflow(perf_event *event,perf_overflow_fn fn,void *arg){
	if(!event)return;
	__atomic_store_n(&event->overflow_arg,arg,__ATOMIC_RELAXED);
	__atomic_store_n(&event->overflow,fn,__ATOMIC_RELEASE);
}

void perf_event_overflow(perf_event *event){
	struct perf_throttle *throttle;
	perf_overflow_fn fn;
	uintn_t irq_flags;
	void*arg;
	if(!event||!event->added)return;
	__atomic_add_fetch(&event->overflow_count,1,__ATOMIC_RELAXED);
	fn=__atomic_load_n(&event->overflow,__ATOMIC_ACQUIRE);
	arg=__atomic_load_n(&event->overflow_arg,__ATOMIC_RELAXED);
	if(fn)fn(event,arg);
	/* A period of one event overflows again before the interrupt returns, so the CPU does nothing else. */
	irq_flags=irq_save();
	if((throttle=perf_throttle_get())&&++throttle->overflows>=PERF_TICK_MAX_OVERFLOWS&&
	   !event->throttled&&event->pmu->ops->stop){
		event->pmu->ops->stop(event,0);
		event->throttled=true;
		event->throttle_next=throttle->events;
		throttle->events=event;
	}
	irq_restore(irq_flags);
}

bool perf_pmu_handle_irq(perf_pmu *pmu){
	uintn_t lock_flags;
	bool handled;
	if(!pmu||!pmu->ops||!pmu->ops->handle_irq)return false;
	lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	if(!pmu->registered){
		spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
		return false;
	}
	pmu->users++;
	spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
	handled=pmu->ops->handle_irq(pmu);
	lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	if(pmu->users)pmu->users--;
	spinlock_unlock_irqrestore(&perf_registry_lock,lock_flags);
	return handled;
}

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
#include <kernel/log.h>
#include <kernel/perf.h>
typedef struct task task;
#include <kernel/driver/cpu.h>

#define PERF_MAX_PMUS 8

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
	perf_pmu *pmu;
	uintn_t lock_flags=spinlock_lock_irqsave(&perf_registry_lock);
	pmu=perf_pmu_used?perf_pmus[0]:NULL;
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
	if(unlikely(attr->sample_type||attr->read_format))RET(EOPNOTSUPP);
	if(unlikely(attr->type!=PERF_TYPE_HARDWARE&&
		attr->type!=PERF_TYPE_HW_CACHE&&attr->type!=PERF_TYPE_RAW))
		RET(EOPNOTSUPP);
	return 0;
}

static bool perf_event_on_cpu(const perf_event *event){
	cpu *current=cpu_get_current();
	/* An unplaced task event may be installed on whichever CPU schedules it. */
	return current&&(!event->added||current->index==event->cpu);
}

int perf_event_init(perf_event *event,const struct perf_event_attr *attr,
	perf_pmu *pmu){
	int r;
	cpu *current;
	size_t attr_size;
	if(unlikely(!event))RET(EINVAL);
	if((r=perf_attr_validate(attr))!=0)return r;
	if(!pmu)pmu=perf_pmu_default();
	if(unlikely(!pmu||!pmu->registered||!pmu->ops))RET(ENODEV);
	memzero(event,sizeof(*event));
	event->pmu=pmu;
	attr_size=attr->size?attr->size:sizeof(*attr);
	memcpy(&event->attr,attr,attr_size);
	if(!event->attr.size)event->attr.size=sizeof(*attr);
	event->config=event->attr.config;
	event->index=-1;
	event->period=event->attr.sample_period;
	current=cpu_get_current();
	event->cpu=current?current->index:0;
	if(pmu->ops->event_init&&(r=pmu->ops->event_init(event))!=0)return r;
	return 0;
}

int perf_event_add(perf_event *event,unsigned flags){
	uintn_t lock_flags;
	int r;
	if(unlikely(!event||!event->pmu||!event->pmu->ops))RET(EINVAL);
	if(unlikely(!perf_event_on_cpu(event)))RET(EXDEV);
	if(unlikely(event->added))RET(EALREADY);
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
		if(r){perf_event_del(event,flags);return r;}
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

int perf_event_stop(perf_event *event,unsigned flags){
	if(unlikely(!event||!event->added))RET(EINVAL);
	if(unlikely(!perf_event_on_cpu(event)))RET(EXDEV);
	if(!event->enabled)return 0;
	if(event->pmu->ops->stop)event->pmu->ops->stop(event,flags);
	event->enabled=false;
	return 0;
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
	perf_overflow_fn fn;
	void*arg;
	if(!event||!event->added)return;
	__atomic_add_fetch(&event->overflow_count,1,__ATOMIC_RELAXED);
	fn=__atomic_load_n(&event->overflow,__ATOMIC_ACQUIRE);
	arg=__atomic_load_n(&event->overflow_arg,__ATOMIC_RELAXED);
	if(fn)fn(event,arg);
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

struct perf_test_state {
	bool used;
	uint64_t value;
};

static int perf_test_event_init(perf_event*event){
	return event->attr.type==PERF_TYPE_RAW?0:EOPNOTSUPP;
}

static int perf_test_add(perf_event*event,unsigned flags){
	struct perf_test_state*state=event->pmu->private;
	(void)flags;
	if(state->used)return EBUSY;
	state->used=true;
	event->index=0;
	return 0;
}

static void perf_test_del(perf_event*event,unsigned flags){
	struct perf_test_state*state=event->pmu->private;
	(void)flags;
	state->used=false;
}

static uint64_t perf_test_read(perf_event*event){
	struct perf_test_state*state=event->pmu->private;
	return ++state->value;
}

static void perf_test_reset(perf_event*event){
	struct perf_test_state*state=event->pmu->private;
	state->value=0;
}

static const perf_pmu_ops perf_test_ops={
	.event_init=perf_test_event_init,
	.add=perf_test_add,
	.del=perf_test_del,
	.read=perf_test_read,
	.reset=perf_test_reset,
};

int perf_selftest(void){
	struct perf_event_attr attr={
		.type=PERF_TYPE_RAW,
		.size=sizeof(attr),
		.config=0x11,
		.flags=PERF_ATTR_DISABLED,
	};
	struct perf_test_state state={0};
	perf_pmu pmu={
		.name="perf-selftest",
		.counter_count=1,
		.ops=&perf_test_ops,
		.private=&state,
	};
	perf_event event,other,short_event;
	struct perf_event_attr short_attr=attr,bad_attr=attr;
	uint64_t before,after;
	int r;
	if((r=perf_pmu_register(&pmu))!=0)return r;
	short_attr.size=PERF_ATTR_SIZE_VER0;
	if((r=perf_event_init(&short_event,&short_attr,&pmu))!=0)goto unregister;
	bad_attr.size=PERF_ATTR_SIZE_VER0-1;
	if(perf_event_init(&short_event,&bad_attr,&pmu)!=EINVAL){r=EIO;goto unregister;}
	if((r=perf_event_init(&event,&attr,&pmu))!=0)goto unregister;
	if((r=perf_event_init(&other,&attr,&pmu))!=0)goto unregister;
	if((r=perf_event_add(&event,0))!=0)goto unregister;
	if(perf_event_add(&other,0)!=EBUSY){r=EIO;goto delete;}
	if((r=perf_event_start(&event,0))!=0)goto delete;
	before=perf_event_read(&event);
	after=perf_event_read(&event);
	if(after<=before){r=EIO;goto delete;}
	if((r=perf_event_reset(&event))!=0)goto delete;
	if(perf_event_read(&event)!=1){r=EIO;goto delete;}
	r=0;
	delete:perf_event_del(&event,0);
	unregister:
	perf_pmu_unregister(&pmu);
	return r;
}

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
	unsigned i;
	if(unlikely(!pmu||!pmu->name[0]||!pmu->ops))RET(EINVAL);
	if(unlikely(!pmu->counter_count))RET(EINVAL);
	spinlock_lock(&perf_registry_lock);
	for(i=0;i<perf_pmu_used;i++)
		if(perf_pmus[i]==pmu||!strcmp(perf_pmus[i]->name,pmu->name)){
			spinlock_unlock(&perf_registry_lock);
			RET(EEXIST);
		}
	if(unlikely(perf_pmu_used>=PERF_MAX_PMUS)){
		spinlock_unlock(&perf_registry_lock);
		RET(ENOSPC);
	}
	spinlock_init(&pmu->lock);
	pmu->registered=true;
	perf_pmus[perf_pmu_used++]=pmu;
	spinlock_unlock(&perf_registry_lock);
	log_info("registered PMU %s with %u counters",pmu->name,pmu->counter_count);
	return 0;
}

int perf_pmu_unregister(perf_pmu *pmu){
	unsigned i;
	if(unlikely(!pmu))RET(EINVAL);
	spinlock_lock(&perf_registry_lock);
	for(i=0;i<perf_pmu_used;i++)if(perf_pmus[i]==pmu){
		for(;i+1<perf_pmu_used;i++)perf_pmus[i]=perf_pmus[i+1];
		perf_pmus[--perf_pmu_used]=NULL;
		pmu->registered=false;
		spinlock_unlock(&perf_registry_lock);
		return 0;
	}
	spinlock_unlock(&perf_registry_lock);
	RET(ENOENT);
}

perf_pmu *perf_pmu_default(void){
	perf_pmu *pmu;
	spinlock_lock(&perf_registry_lock);
	pmu=perf_pmu_used?perf_pmus[0]:NULL;
	spinlock_unlock(&perf_registry_lock);
	return pmu;
}

unsigned perf_pmu_count(void){
	unsigned n;
	spinlock_lock(&perf_registry_lock);
	n=perf_pmu_used;
	spinlock_unlock(&perf_registry_lock);
	return n;
}

static int perf_attr_validate(const struct perf_event_attr *attr){
	if(unlikely(!attr))RET(EINVAL);
	if(unlikely(attr->type>=PERF_TYPE_MAX))RET(EINVAL);
	if(unlikely(attr->size&&(
		attr->size<PERF_ATTR_SIZE_VER0||attr->size>sizeof(*attr))))RET(EINVAL);
	if(unlikely(attr->type!=PERF_TYPE_HARDWARE&&
		attr->type!=PERF_TYPE_HW_CACHE&&attr->type!=PERF_TYPE_RAW))
		RET(EOPNOTSUPP);
	return 0;
}

static bool perf_event_on_cpu(const perf_event *event){
	cpu *current=cpu_get_current();
	return current&&current->index==event->cpu;
}

int perf_event_init(perf_event *event,const struct perf_event_attr *attr,
	perf_pmu *pmu){
	int r;
	cpu *current;
	if(unlikely(!event))RET(EINVAL);
	if((r=perf_attr_validate(attr))!=0)return r;
	if(!pmu)pmu=perf_pmu_default();
	if(unlikely(!pmu||!pmu->registered||!pmu->ops))RET(ENODEV);
	memzero(event,sizeof(*event));
	event->pmu=pmu;
	event->attr=*attr;
	event->config=attr->config;
	event->index=-1;
	event->period=attr->sample_period;
	current=cpu_get_current();
	event->cpu=current?current->index:0;
	if(pmu->ops->event_init&&(r=pmu->ops->event_init(event))!=0)return r;
	return 0;
}

int perf_event_add(perf_event *event,unsigned flags){
	int r;
	if(unlikely(!event||!event->pmu||!event->pmu->ops))RET(EINVAL);
	if(unlikely(!perf_event_on_cpu(event)))RET(EXDEV);
	if(unlikely(event->added))RET(EALREADY);
	if(unlikely(event->pmu->ops->add==NULL))RET(EOPNOTSUPP);
	if((r=event->pmu->ops->add(event,flags))!=0)return r;
	event->added=true;
	if(!(event->attr.flags&PERF_ATTR_DISABLED)){
		r=perf_event_start(event,flags);
		if(r){event->added=false;event->pmu->ops->del(event,flags);return r;}
	}
	return 0;
}

int perf_event_del(perf_event *event,unsigned flags){
	if(unlikely(!event||!event->pmu||!event->added))RET(EINVAL);
	if(unlikely(!perf_event_on_cpu(event)))RET(EXDEV);
	if(event->enabled)perf_event_stop(event,flags);
	if(event->pmu->ops->del)event->pmu->ops->del(event,flags);
	event->added=false;
	event->index=-1;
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
	event->count=0;
	event->last_count=0;
	event->overflow_count=0;
	if(event->pmu&&event->pmu->ops->reset)event->pmu->ops->reset(event);
	return 0;
}

void perf_event_set_overflow(perf_event *event,perf_overflow_fn fn,void *arg){
	if(!event)return;
	event->overflow=fn;
	event->overflow_arg=arg;
}

void perf_event_overflow(perf_event *event){
	if(!event)return;
	event->overflow_count++;
	if(event->overflow)event->overflow(event,event->overflow_arg);
}

bool perf_pmu_handle_irq(perf_pmu *pmu){
	return pmu&&pmu->registered&&pmu->ops&&pmu->ops->handle_irq?
		pmu->ops->handle_irq(pmu):false;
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
	perf_event event,other;
	uint64_t before,after;
	int r;
	if((r=perf_pmu_register(&pmu))!=0)return r;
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

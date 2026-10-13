/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Minimal Linux-style clocksource and clockevent core.
 */

#define TAG "time"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<time.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/clockevent.h>
#include<kernel/task/task.h>
#include<kernel/core/spinlock.h>

extern void sched_wake_expired(void);

static spinlock time_lock=spinlock_initiator;
static clocksource*current_source;
static clockevent_device*current_event;

static uint64_t source_mask(unsigned bits){
	return bits>=64?UINT64_MAX:bits?BITMASK(bits):UINT64_MAX;
}

int clocksource_register(clocksource*source){
	clocksource*old;
	if(unlikely(!source||!source->name||!source->read||!source->frequency))RET(EINVAL);
	if(!source->mask_bits)source->mask_bits=64;
	source->mask=source_mask(source->mask_bits);
	source->origin=source->read(source)&source->mask;
	spinlock_lock(&time_lock);
	if(source->registered){
		spinlock_unlock(&time_lock);
		RET(EALREADY);
	}
	old=current_source;
	if(old&&old->rating>source->rating){
		spinlock_unlock(&time_lock);
		RET(EBUSY);
	}
	source->registered=true;
	__atomic_store_n(&current_source,source,__ATOMIC_RELEASE);
	spinlock_unlock(&time_lock);
	log_info("clocksource: %s at %"FMT_U64" Hz",source->name,source->frequency);
	return 0;
}

int clocksource_set_frequency(clocksource*source,uint64_t frequency){
	if(unlikely(!source||!source->registered||!frequency))RET(EINVAL);
	spinlock_lock(&time_lock);
	source->frequency=frequency;
	spinlock_unlock(&time_lock);
	return 0;
}

clocksource*clocksource_get_current(void){
	return __atomic_load_n(&current_source,__ATOMIC_ACQUIRE);
}

uint64_t clocksource_read(void){
	clocksource*source=clocksource_get_current();
	if(source)return source->read(source)&source->mask;
	return 0;
}

uint64_t clocksource_elapsed(void){
	clocksource*source=clocksource_get_current();
	uint64_t now;
	if(unlikely(!source))return 0;
	now=source->read(source)&source->mask;
	return (now-source->origin)&source->mask;
}

uint64_t clocksource_frequency(void){
	clocksource*source=clocksource_get_current();
	return source?source->frequency:0;
}

bool clocksource_is_initialized(void){
	return clocksource_get_current()!=NULL;
}

uint64_t timer_read_freq(void){
	return clocksource_frequency();
}

uint64_t timer_read_tick(void){
	return clocksource_elapsed();
}

time_t timer_read_second(void){
	uint64_t frequency=timer_read_freq();
	return frequency?timer_read_tick()/frequency:0;
}

uint64_t timer_read_milliseconds(void){
	uint64_t frequency=timer_read_freq();
	uint64_t tick;
	if(!frequency)return 0;
	tick=timer_read_tick();
	return (tick/frequency)*1000+(tick%frequency)*1000/frequency;
}

bool timer_read_timespec(timespec*ts){
	uint64_t frequency,tick;
	if(unlikely(!ts))return false;
	memzero(ts,sizeof(*ts));
	frequency=timer_read_freq();
	if(unlikely(!frequency))return false;
	tick=timer_read_tick();
	ts->tv_sec=(time_t)(tick/frequency);
	ts->tv_nsec=(int64_t)((tick%frequency)*1000000000ULL/frequency);
	return true;
}

bool timer_is_initialized(void){
	return clocksource_is_initialized();
}

static bool clockevent_irq(unsigned irq,void*arg){
	clockevent_device*event=(clockevent_device*)arg;
	(void)irq;
	if(unlikely(!event||!event->started||!event->set_next_event))return false;
	/* Rearm before invoking the handler, as the timer PPI is level-triggered. */
	if(unlikely(event->set_next_event(event->tick_cycles,event)!=0))return false;
	if(event->event_handler)event->event_handler(event);
	return true;
}

static void clockevent_tick(clockevent_device*event){
	(void)event;
	sched_wake_expired();
	sched_tick();
}

int clockevent_register(clockevent_device*event){
	clockevent_device*old;
	if(unlikely(!event||!event->name||event->irq>=IRQ_COUNT||!event->frequency||!event->set_next_event))RET(EINVAL);
	if(!event->tick_cycles)event->tick_cycles=MAX(event->frequency/100,1);
	if(!event->min_delta)event->min_delta=1;
	if(!event->max_delta)event->max_delta=UINT64_MAX;
	if(!event->event_handler)event->event_handler=clockevent_tick;
	spinlock_lock(&time_lock);
	if(event->registered){
		spinlock_unlock(&time_lock);
		RET(EALREADY);
	}
	old=current_event;
	if(old&&old->rating>=event->rating){
		spinlock_unlock(&time_lock);
		RET(EBUSY);
	}
	event->registered=true;
	__atomic_store_n(&current_event,event,__ATOMIC_RELEASE);
	spinlock_unlock(&time_lock);
	log_info("clockevent: %s irq %u at %"FMT_U64" Hz",event->name,event->irq,event->frequency);
	return 0;
}

clockevent_device*clockevent_get_current(void){
	return __atomic_load_n(&current_event,__ATOMIC_ACQUIRE);
}

int clockevent_start(clockevent_device*event){
	int r;
	if(unlikely(!event||!event->registered))RET(EINVAL);
	if(event->started)return clockevent_start_current_cpu();
	r=irq_register(event->irq,clockevent_irq,event,event->name);
	if(r&&r!=EEXIST)RET(r);
	event->started=true;
	irq_enable(event->irq);
	return clockevent_start_current_cpu();
}

int clockevent_start_current_cpu(void){
	clockevent_device*event=clockevent_get_current();
	if(unlikely(!event||!event->registered||!event->started))RET(ENODEV);
	if(event->shutdown)event->shutdown(event);
	if(event->set_next_event(event->tick_cycles,event)!=0)RET(EIO);
	irq_enable(event->irq);
	return 0;
}

bool clockevent_is_initialized(void){
	clockevent_device*event=clockevent_get_current();
	return event&&event->started;
}

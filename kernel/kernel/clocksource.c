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
#include<kernel/core/panic.h>
#include<kernel/time/timer.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/clockevent.h>
#include<kernel/task/task.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpu.h>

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

/*
 * A per-CPU clockevent ticks periodically, and fires early for a sleeper's
 * deadline when that comes first, so sleeps are not rounded up to a tick.
 * Times are clocksource cycles; zero means this CPU's timer is not running.
 */
typedef struct clockevent_cpu{
	uint64_t tick_at;
	uint64_t armed_at;
}clockevent_cpu;

#define CLOCKEVENT_MAX_CPUS 512U
static clockevent_cpu clockevent_cpus[CLOCKEVENT_MAX_CPUS];

static clockevent_cpu*clockevent_cpu_get(clockevent_device*event){
	cpu*c;
	if(!event->per_cpu||!clocksource_is_initialized())return NULL;
	if(unlikely(!(c=cpu_get_current())||c->index>=CLOCKEVENT_MAX_CPUS))return NULL;
	return &clockevent_cpus[c->index];
}

static int clockevent_arm(clockevent_device*event,clockevent_cpu*state,uint64_t now,uint64_t at){
	uint64_t cycles=at>now?at-now:0;
	state->armed_at=at;
	return event->set_next_event(MIN(MAX(cycles,event->min_delta),event->max_delta),event);
}

static bool clockevent_irq(unsigned irq,void*arg){
	clockevent_device*event=(clockevent_device*)arg;
	clockevent_cpu*state;
	uint64_t now;
	(void)irq;
	if(unlikely(!event||!event->started||!event->set_next_event))return false;
	/* Rearm before invoking the handler, as the timer PPI is level-triggered. */
	if(!(state=clockevent_cpu_get(event))||!state->tick_at){
		if(unlikely(event->set_next_event(event->tick_cycles,event)!=0))return false;
	}else if((now=clocksource_elapsed())<state->tick_at){
		/* Early for a deadline: the tick stays where it was. */
		if(unlikely(clockevent_arm(event,state,now,state->tick_at)!=0))return false;
		sched_wake_expired();
		return true;
	}else{
		state->tick_at=now+event->tick_cycles;
		if(unlikely(clockevent_arm(event,state,now,state->tick_at)!=0))return false;
	}
	if(event->event_handler)event->event_handler(event);
	return true;
}

bool clockevent_handle_irq(void){
	if(unlikely(kern_panic_in_progress()))
		kern_panic_stop_peer();
	clockevent_device*event=clockevent_get_current();
	if(!event||!event->registered)return false;
	irq_account_local();
	return clockevent_irq(IRQ_SPURIOUS,event);
}

/*
 * Fire this CPU's clockevent by the time timer_read_milliseconds() reaches
 * ms, if that is before what it is armed for. Any CPU's interrupt wakes every
 * expired sleeper, so the CPU publishing a deadline arms its own timer.
 */
void clockevent_set_deadline(uint64_t ms){
	clockevent_device*event=clockevent_get_current();
	clockevent_cpu*state;
	uint64_t frequency=clocksource_frequency(),at,now;
	uintn_t flags;
	if(!ms||!event||!event->started||!frequency)return;
	at=(ms/1000)*frequency+((ms%1000)*frequency+999)/1000;
	flags=irq_save();
	now=clocksource_elapsed();
	if((state=clockevent_cpu_get(event))&&state->tick_at&&at<state->armed_at){
		if(now<state->armed_at)clockevent_arm(event,state,now,at);
		/*
		 * The armed time is already behind and the interrupt has not been
		 * taken yet: this CPU's one-shot tick is stopped.  Rearm on the
		 * earliest event instead of dropping the request, so a delayed or
		 * lost timer interrupt cannot leave scheduling without a heartbeat.
		 */
		else clockevent_arm(event,state,now,now);
	}
	irq_restore(flags);
}

static void clockevent_tick(clockevent_device*event){
	(void)event;
	sched_wake_expired();
	sched_tick();
}

int clockevent_register(clockevent_device*event){
	clockevent_device*old;
	if(unlikely(!event||!event->name||event->irq>=IRQ_COUNT||!event->frequency||!event->set_next_event))RET(EINVAL);
	if(!event->tick_cycles)event->tick_cycles=MAX(event->frequency/SCHED_TICK_HZ,1);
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
	clockevent_cpu*state;
	uintn_t flags;
	int r;
	if(unlikely(!event||!event->registered||!event->started))RET(ENODEV);
	if(event->shutdown)event->shutdown(event);
	flags=irq_save();
	if((state=clockevent_cpu_get(event))){
		uint64_t now=clocksource_elapsed();
		state->tick_at=now+event->tick_cycles;
		r=clockevent_arm(event,state,now,state->tick_at);
	}else r=event->set_next_event(event->tick_cycles,event);
	irq_restore(flags);
	if(r!=0)RET(EIO);
	irq_enable(event->irq);
	return 0;
}

bool clockevent_is_initialized(void){
	clockevent_device*event=clockevent_get_current();
	return event&&event->started;
}

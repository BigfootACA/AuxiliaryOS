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
static clocksource*clocksource_list;
static clockevent_device*current_event;

static uint64_t source_mask(unsigned bits){
	return bits>=64?UINT64_MAX:bits?BITMASK(bits):UINT64_MAX;
}

static uint64_t clocksource_extend_locked(clocksource*source,uint64_t raw){
	raw&=source->mask;
	if(raw<source->epoch)source->epoch_carry+=source->mask+1;
	source->epoch=raw;
	return raw+source->epoch_carry;
}

static uint64_t clocksource_sample_locked(clocksource*source){
	return clocksource_extend_locked(source,source->read(source));
}

static uint64_t clocksource_convert_cycles(uint64_t cycles,uint64_t from,
	uint64_t to){
#if defined(__SIZEOF_INT128__)
	uint128_t converted=(uint128_t)cycles*to;
	converted=(converted+from-1)/from;
	if(converted>UINT64_MAX)return UINT64_MAX;
	return (uint64_t)converted;
#else
	uint64_t hi=0,lo=0,add_hi=0,add_lo=cycles;
	uint64_t rem=0,result=0;
	bool overflow=false;
	if(!from)return UINT64_MAX;
	while(to){
		if(to&1){
			uint64_t old=lo;
			lo+=add_lo;
			hi+=add_hi+(lo<old);
		}
		to>>=1;
		if(to){
			add_hi=(add_hi<<1)|(add_lo>>63);
			add_lo<<=1;
		}
	}
	if(hi>=from)return UINT64_MAX;
	for(int bit=127;bit>=0;bit--){
		uint64_t input=bit>=64?(hi>>(bit-64))&1:(lo>>bit)&1;
		bool carry=(rem>>63)!=0;
		rem=(rem<<1)|input;
		if(carry||rem>=from){
			rem-=from;
			if(bit>=64)overflow=true;
			else result|=(uint64_t)1<<bit;
		}
	}
	if(overflow||(result==UINT64_MAX&&rem))return UINT64_MAX;
	if(rem)result++;
	return result;
#endif
}

static void clocksource_read_snapshot(uint64_t*frequency,uint64_t*elapsed){
	clocksource*source;
	uint64_t extended,origin;
	uintn_t flags=spinlock_lock_irqsave(&time_lock);
	source=current_source;
	if(source){
		*frequency=source->frequency;
		extended=clocksource_sample_locked(source);
		origin=source->origin;
		*elapsed=extended-origin;
	}else *frequency=*elapsed=0;
	spinlock_unlock_irqrestore(&time_lock,flags);
}

static clocksource*clocksource_best_locked(clocksource*exclude,
	clocksource*prefer){
	clocksource*source,*best=NULL;
	for(source=clocksource_list;source;source=source->next){
		if(source==exclude)continue;
		if(!best||source->rating>best->rating||
			(source==prefer&&source->rating==best->rating))best=source;
	}
	return best;
}

static void clocksource_switch_locked(clocksource*source){
	clocksource*old=current_source;
	uint64_t elapsed=0,raw;
	if(old==source)return;
	if(old)elapsed=clocksource_convert_cycles(
		clocksource_sample_locked(old)-old->origin,
		old->frequency,source->frequency);
	raw=source->read(source)&source->mask;
	source->epoch=raw;
	source->epoch_carry=0;
	source->origin=raw-elapsed;
	__atomic_store_n(&current_source,source,__ATOMIC_RELEASE);
}

int clocksource_register(clocksource*source){
	clocksource*best;
	uint64_t raw;
	uintn_t flags;
	if(unlikely(!source||!source->name||!source->read||!source->frequency))RET(EINVAL);
	if(!source->mask_bits)source->mask_bits=64;
	source->mask=source_mask(source->mask_bits);
	flags=spinlock_lock_irqsave(&time_lock);
	if(source->registered){
		spinlock_unlock_irqrestore(&time_lock,flags);
		RET(EALREADY);
	}
	raw=source->read(source)&source->mask;
	source->epoch=raw;
	source->epoch_carry=0;
	source->origin=raw;
	source->next=clocksource_list;
	source->registered=true;
	clocksource_list=source;
	best=clocksource_best_locked(NULL,current_source);
	if(best!=current_source)clocksource_switch_locked(best);
	spinlock_unlock_irqrestore(&time_lock,flags);
	log_info("clocksource: %s at %"FMT_U64" Hz",source->name,source->frequency);
	return 0;
}

int clocksource_unregister(clocksource*source){
	clocksource*best;
	clocksource**link;
	uintn_t flags;
	if(unlikely(!source))RET(EINVAL);
	flags=spinlock_lock_irqsave(&time_lock);
	if(!source->registered){
		spinlock_unlock_irqrestore(&time_lock,flags);
		RET(EINVAL);
	}
	best=clocksource_best_locked(source,NULL);
	if(current_source==source&&!best){
		spinlock_unlock_irqrestore(&time_lock,flags);
		RET(EBUSY);
	}
	for(link=&clocksource_list;*link&&*link!=source;link=&(*link)->next);
	if(!*link){
		spinlock_unlock_irqrestore(&time_lock,flags);
		RET(EINVAL);
	}
	*link=source->next;
	source->next=NULL;
	source->registered=false;
	if(current_source==source)clocksource_switch_locked(best);
	spinlock_unlock_irqrestore(&time_lock,flags);
	return 0;
}

int clocksource_set_frequency(clocksource*source,uint64_t frequency){
	uint64_t after;
	uintn_t flags;
	if(unlikely(!source||!source->registered||!frequency))RET(EINVAL);
	flags=spinlock_lock_irqsave(&time_lock);
	source->frequency=frequency;
	after=source->read(source)&source->mask;
	clocksource_extend_locked(source,after);
	spinlock_unlock_irqrestore(&time_lock,flags);
	return 0;
}

clocksource*clocksource_get_current(void){
	return __atomic_load_n(&current_source,__ATOMIC_ACQUIRE);
}

uint64_t clocksource_read(void){
	clocksource*source;
	uintn_t flags;
	uint64_t raw;
	flags=spinlock_lock_irqsave(&time_lock);
	source=current_source;
	if(!source){
		spinlock_unlock_irqrestore(&time_lock,flags);
		return 0;
	}
	raw=clocksource_extend_locked(source,source->read(source));
	spinlock_unlock_irqrestore(&time_lock,flags);
	return raw;
}

uint64_t clocksource_elapsed(void){
	clocksource*source;
	uint64_t extended,origin;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&time_lock);
	source=current_source;
	if(!source){
		spinlock_unlock_irqrestore(&time_lock,flags);
		return 0;
	}
	extended=clocksource_sample_locked(source);
	origin=source->origin;
	spinlock_unlock_irqrestore(&time_lock,flags);
	return extended-origin;
}

uint64_t clocksource_wrap_test(uint64_t raw1,uint64_t raw2,uint64_t mask){
	uint64_t first=raw1&mask,second=raw2&mask,carry=0;
	if(second<first)carry=mask+1;
	return second+carry;
}

uint64_t clocksource_frequency(void){
	clocksource*source;
	uint64_t frequency;
	uintn_t flags=spinlock_lock_irqsave(&time_lock);
	source=current_source;
	frequency=source?source->frequency:0;
	spinlock_unlock_irqrestore(&time_lock,flags);
	return frequency;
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
	uint64_t frequency,tick;
	clocksource_read_snapshot(&frequency,&tick);
	return frequency?tick/frequency:0;
}

uint64_t timer_read_milliseconds(void){
	uint64_t frequency,tick;
	clocksource_read_snapshot(&frequency,&tick);
	if(!frequency)return 0;
	return (tick/frequency)*1000+(tick%frequency)*1000/frequency;
}

uint64_t timer_timespec_ms(int64_t sec,int64_t nsec){
	uint64_t fraction=(uint64_t)(nsec+999999)/1000000;
	if(sec<0)return 0;
	return (uint64_t)sec>(UINT64_MAX-fraction)/1000?
		UINT64_MAX:(uint64_t)sec*1000+fraction;
}

uint64_t timer_timeval_ms(int64_t sec,int64_t usec){
	return timer_timespec_ms(sec,usec*(int64_t)1000);
}

uint64_t timer_deadline(uint64_t now,uint64_t delay){
	return delay>UINT64_MAX-now?UINT64_MAX:now+delay;
}

bool timer_read_timespec(timespec*ts){
	uint64_t frequency,tick;
	if(unlikely(!ts))return false;
	memzero(ts,sizeof(*ts));
	clocksource_read_snapshot(&frequency,&tick);
	if(unlikely(!frequency))return false;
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
 * Deadlines use nanoseconds across clocksource changes; zero is not running.
 */
typedef struct clockevent_cpu{
	uint64_t tick_at;
	uint64_t armed_at;
}clockevent_cpu;

#define CLOCKEVENT_MAX_CPUS 512U
#define CLOCKEVENT_TIME_HZ UINT64_C(1000000000)
static clockevent_cpu clockevent_cpus[CLOCKEVENT_MAX_CPUS];

static clockevent_cpu*clockevent_cpu_get(clockevent_device*event){
	cpu*c;
	if(!event->per_cpu||!clocksource_is_initialized())return NULL;
	if(unlikely(!(c=cpu_get_current())||c->index>=CLOCKEVENT_MAX_CPUS))return NULL;
	return &clockevent_cpus[c->index];
}

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
bool clockevent_test_snapshot(uint64_t*frequency,uint64_t*tick,uint64_t*armed){
	clockevent_device*event=clockevent_get_current();
	clockevent_cpu*state=event?clockevent_cpu_get(event):NULL;
	if(!state||!state->tick_at)return false;
	*frequency=CLOCKEVENT_TIME_HZ;
	*tick=state->tick_at;
	*armed=state->armed_at;
	return true;
}
#endif

static uint64_t clockevent_now_ns(void){
	uint64_t frequency,tick;
	clocksource_read_snapshot(&frequency,&tick);
	return frequency?clocksource_convert_cycles(tick,frequency,CLOCKEVENT_TIME_HZ):0;
}

static uint64_t clockevent_tick_ns(clockevent_device*event){
	return clocksource_convert_cycles(event->tick_cycles,event->frequency,CLOCKEVENT_TIME_HZ);
}

static int clockevent_arm(clockevent_device*event,clockevent_cpu*state,uint64_t now,uint64_t at){
	uint64_t cycles=clocksource_convert_cycles(at>now?at-now:0,CLOCKEVENT_TIME_HZ,event->frequency);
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
	}else if((now=clockevent_now_ns())<state->tick_at){
		/* Early for a deadline: the tick stays where it was. */
		if(unlikely(clockevent_arm(event,state,now,state->tick_at)!=0))return false;
		sched_wake_expired();
		return true;
	}else{
		state->tick_at=timer_deadline(now,clockevent_tick_ns(event));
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
	uint64_t at,now;
	uintn_t flags;
	if(!ms||!event||!event->started)return;
	flags=irq_save();
	at=ms>UINT64_MAX/1000000?UINT64_MAX:ms*1000000;
	now=clockevent_now_ns();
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
	uintn_t flags=spinlock_lock_irqsave(&time_lock);
	if(event->registered){
		spinlock_unlock_irqrestore(&time_lock,flags);
		RET(EALREADY);
	}
	old=current_event;
	if(old&&old->rating>=event->rating){
		spinlock_unlock_irqrestore(&time_lock,flags);
		RET(EBUSY);
	}
	event->registered=true;
	__atomic_store_n(&current_event,event,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&time_lock,flags);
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
		uint64_t now=clockevent_now_ns();
		state->tick_at=timer_deadline(now,clockevent_tick_ns(event));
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

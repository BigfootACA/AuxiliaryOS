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
#include<kernel/core/seqcount.h>
#include<kernel/time/timer.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/clockevent.h>
#include<kernel/task/task.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpu.h>

extern void sched_wake_expired(void);

static spinlock time_lock=spinlock_initiator;
static seqcount_t time_seq=seqcount_initiator;
static clocksource*current_source;
static clocksource*raw_source;
static clocksource*clocksource_list;
static clockevent_device*current_event;
static clocksource*active_source;
static uint64_t active_cycles;
static clocksource_timebase active_time;

typedef struct clocksource_snapshot{
	clocksource*source;
	uint64_t base_cycles;
	uint64_t base_ns;
	uint64_t base_frac;
	uint64_t mult;
	uint64_t max_delta;
	uint64_t mask;
	uint64_t frequency;
	unsigned shift;
}clocksource_snapshot;

static clocksource_snapshot time_snapshot;

#define CLOCKEVENT_TIME_HZ CLOCKSOURCE_TICK_HZ

static uint64_t source_mask(unsigned bits){
	return bits>=64?UINT64_MAX:bits?BITMASK(bits):UINT64_MAX;
}

uint64_t clocksource_cycle_delta(uint64_t base,uint64_t raw,uint64_t mask){
	return (raw-(base&mask))&mask;
}

static uint64_t clocksource_mul_div(uint64_t value,uint64_t multiplier,
	uint64_t divisor,bool round_up){
#if defined(__SIZEOF_INT128__)
	uint128_t product,quotient;
	if(!divisor)return UINT64_MAX;
	product=(uint128_t)value*multiplier;
	quotient=product/divisor;
	if(round_up&&product%divisor)quotient++;
	if(quotient>UINT64_MAX)return UINT64_MAX;
	return (uint64_t)quotient;
#else
	uint64_t hi=0,lo=0,add_hi=0,add_lo=value;
	uint64_t rem=0,result=0;
	bool overflow=false;
	if(!divisor)return UINT64_MAX;
	while(multiplier){
		if(multiplier&1){
			uint64_t old=lo;
			lo+=add_lo;
			hi+=add_hi+(lo<old);
		}
		multiplier>>=1;
		if(multiplier){
			add_hi=(add_hi<<1)|(add_lo>>63);
			add_lo<<=1;
		}
	}
	if(hi>=divisor)return UINT64_MAX;
	for(int bit=127;bit>=0;bit--){
		uint64_t input=bit>=64?(hi>>(bit-64))&1:(lo>>bit)&1;
		bool carry=(rem>>63)!=0;
		rem=(rem<<1)|input;
		if(carry||rem>=divisor){
			rem-=divisor;
			if(bit>=64)overflow=true;
			else result|=(uint64_t)1<<bit;
		}
	}
	if(overflow)return UINT64_MAX;
	if(round_up&&rem){
		if(result==UINT64_MAX)return UINT64_MAX;
		result++;
	}
	return result;
#endif
}

static uint64_t clocksource_convert_cycles(uint64_t cycles,uint64_t from,
	uint64_t to){
	return clocksource_mul_div(cycles,to,from,true);
}

#if !defined(__SIZEOF_INT128__)
static uint64_t clocksource_div128(uint64_t hi,uint64_t lo,uint64_t divisor,
	uint64_t*remainder){
	uint64_t rem=0,result=0;
	bool overflow=false;
	if(!divisor){
		if(remainder)*remainder=0;
		return UINT64_MAX;
	}
	if(hi>=divisor)overflow=true;
	for(int bit=127;bit>=0;bit--){
		uint64_t input=bit>=64?(hi>>(bit-64))&1:(lo>>bit)&1;
		bool carry=(rem>>63)!=0;
		rem=(rem<<1)|input;
		if(carry||rem>=divisor){
			rem-=divisor;
			if(bit<64)result|=(uint64_t)1<<bit;
		}
	}
	if(remainder)*remainder=rem;
	return overflow?UINT64_MAX:result;
}
#endif

static uint64_t clocksource_mul_div_rem(uint64_t value,uint64_t multiplier,
	uint64_t divisor,uint64_t*remainder){
#if defined(__SIZEOF_INT128__)
	uint128_t product;
	if(!divisor){
		if(remainder)*remainder=0;
		return UINT64_MAX;
	}
	product=(uint128_t)value*multiplier;
	if(remainder)*remainder=(uint64_t)(product%divisor);
	return (uint64_t)(product/divisor);
#else
	uint64_t hi=0,lo=0,add_hi=0,add_lo=value;
	uint64_t factor=multiplier;
	if(!divisor){
		if(remainder)*remainder=0;
		return UINT64_MAX;
	}
	while(factor){
		if(factor&1){
			uint64_t old=lo;
			lo+=add_lo;
			hi+=add_hi+(lo<old);
		}
		factor>>=1;
		if(factor){
			add_hi=(add_hi<<1)|(add_lo>>63);
			add_lo<<=1;
		}
	}
	return clocksource_div128(hi,lo,divisor,remainder);
#endif
}

#if !defined(__SIZEOF_INT128__)
static void clocksource_mul64(uint64_t a,uint64_t b,uint64_t*hi,uint64_t*lo){
	uint64_t a0=(uint32_t)a,a1=a>>32;
	uint64_t b0=(uint32_t)b,b1=b>>32;
	uint64_t p00=a0*b0,p01=a0*b1,p10=a1*b0,p11=a1*b1;
	uint64_t mid=(p00>>32)+(uint32_t)p01+(uint32_t)p10;
	*lo=(p00&UINT32_MAX)|(mid<<32);
	*hi=p11+(p01>>32)+(p10>>32)+(mid>>32);
}
#endif

static uint64_t clocksource_scale(uint64_t cycles,uint64_t mult,
	uint64_t fraction,unsigned shift,uint64_t*out_fraction){
#if defined(__SIZEOF_INT128__)
	uint128_t total=(uint128_t)cycles*mult+fraction;
	uint128_t whole=total>>shift;
	uint64_t mask=shift?(UINT64_C(1)<<shift)-1:0;
	if(whole>UINT64_MAX){
		if(out_fraction)*out_fraction=0;
		return UINT64_MAX;
	}
	if(out_fraction)*out_fraction=shift?((uint64_t)total&mask):0;
	return (uint64_t)whole;
#else
	uint64_t hi,lo,old;
	clocksource_mul64(cycles,mult,&hi,&lo);
	old=lo;
	lo+=fraction;
	if(lo<old)hi++;
	if(shift){
		uint64_t result_hi=hi>>shift;
		uint64_t result_lo=(lo>>shift)|(hi<<(64-shift));
		if(result_hi){
			if(out_fraction)*out_fraction=0;
			return UINT64_MAX;
		}
		if(out_fraction)*out_fraction=lo&((UINT64_C(1)<<shift)-1);
		return result_lo;
	}
	if(hi){
		if(out_fraction)*out_fraction=0;
		return UINT64_MAX;
	}
	if(out_fraction)*out_fraction=0;
	return lo;
#endif
}

static uint64_t clocksource_gcd(uint64_t a,uint64_t b){
	while(b){
		uint64_t rem=a%b;
		a=b;
		b=rem;
	}
	return a;
}

static void clocksource_calc_conversion(clocksource_conversion*conv,
	uint64_t from,uint64_t to,uint64_t max_delta,bool round_up){
	uint64_t mult=0,bound=0,reduced_from,gcd;
	unsigned shift=0;
	if(!conv)return;
	memzero(conv,sizeof(*conv));
	if(!from||!to||from>CLOCKSOURCE_MAX_HZ||to>CLOCKSOURCE_MAX_HZ)return;
	for(unsigned s=63;s>0;s--){
		uint64_t candidate=clocksource_mul_div(to,UINT64_C(1)<<s,from,
			round_up);
		if(candidate&&candidate!=UINT64_MAX){
			mult=candidate;
			shift=s;
			break;
		}
	}
	if(!mult)mult=clocksource_mul_div(to,1,from,round_up);
	if(!mult||mult==UINT64_MAX)return;
	/*
	 * The rounded multiplier error is below cycles / 2^shift.  Exact
	 * cycles*to/from have fractional steps of 1/reduced_from, so while
	 * cycles < 2^shift / reduced_from the fast floor is exactly the
	 * exact floor.  Cap max_delta below that so D and D+1 agree.
	 */
	gcd=clocksource_gcd(from,to);
	reduced_from=from/gcd;
	if(shift&&reduced_from)
		bound=((UINT64_C(1)<<shift)-1)/reduced_from;
	if(max_delta<bound)bound=max_delta;
	conv->mult=mult;
	conv->shift=shift;
	conv->max_delta=bound;
}

void clocksource_calc_mult_shift(clocksource_conversion*conv,uint64_t from,
	uint64_t to,uint64_t max_delta){
	clocksource_calc_conversion(conv,from,to,max_delta,true);
}

static void clocksource_calc_mult_shift_floor(clocksource_conversion*conv,
	uint64_t from,uint64_t to,uint64_t max_delta){
	clocksource_calc_conversion(conv,from,to,max_delta,false);
}

static void clocksource_timebase_set_conversion(clocksource_timebase*time,
	uint64_t frequency,const clocksource_conversion*conv){
	unsigned old_shift=time->conv.shift;
	if(time->frequency&&time->fraction&&old_shift&&conv->shift){
		if(conv->shift>old_shift)time->fraction<<=(conv->shift-old_shift);
		else if(conv->shift<old_shift)time->fraction>>=(old_shift-conv->shift);
	}else if(!time->frequency||!conv->shift)time->fraction=0;
	time->frequency=frequency;
	time->conv=*conv;
}

void clocksource_timebase_init(clocksource_timebase*time,uint64_t frequency){
	clocksource_conversion conv;
	if(!time)return;
	memzero(time,sizeof(*time));
	if(!frequency||frequency>CLOCKSOURCE_MAX_HZ)return;
	clocksource_calc_mult_shift(&conv,frequency,CLOCKSOURCE_TICK_HZ,
		UINT64_MAX);
	if(!conv.mult)return;
	time->frequency=frequency;
	time->conv=conv;
}

void clocksource_timebase_rescale(clocksource_timebase*time,uint64_t frequency){
	clocksource_conversion conv;
	if(!time||!frequency||frequency>CLOCKSOURCE_MAX_HZ)return;
	if(time->frequency==frequency&&time->conv.mult)return;
	clocksource_calc_mult_shift(&conv,frequency,CLOCKSOURCE_TICK_HZ,
		UINT64_MAX);
	if(!conv.mult)return;
	clocksource_timebase_set_conversion(time,frequency,&conv);
}

static void clocksource_timebase_fold_exact(clocksource_timebase*time,
	uint64_t cycles){
	uint64_t frequency=time->frequency;
	unsigned shift=time->conv.shift;
	uint64_t whole,rem,part,rem_frac,frac_units,total_frac,carry;
	if(!frequency||!cycles)return;
	if(time->nanoseconds==UINT64_MAX){
		time->fraction=0;
		return;
	}
	whole=cycles/frequency;
	rem=cycles%frequency;
	part=clocksource_mul_div_rem(rem,CLOCKSOURCE_TICK_HZ,frequency,
		&rem_frac);
	if(whole>(UINT64_MAX-part)/CLOCKSOURCE_TICK_HZ){
		time->nanoseconds=UINT64_MAX;
		time->fraction=0;
		return;
	}
	whole=whole*CLOCKSOURCE_TICK_HZ+part;
	frac_units=shift?clocksource_mul_div(rem_frac,UINT64_C(1)<<shift,
		frequency,false):0;
	total_frac=frac_units+time->fraction;
	if(shift){
		carry=total_frac>>shift;
		time->fraction=total_frac&((UINT64_C(1)<<shift)-1);
	}else{
		carry=total_frac;
		time->fraction=0;
	}
	if(whole>UINT64_MAX-carry||
		time->nanoseconds>UINT64_MAX-(whole+carry)){
		time->nanoseconds=UINT64_MAX;
		time->fraction=0;
		return;
	}
	time->nanoseconds+=whole+carry;
}

void clocksource_timebase_fold(clocksource_timebase*time,uint64_t cycles){
	uint64_t fraction=0,add;
	if(!time||!time->frequency||!cycles)return;
	if(time->nanoseconds==UINT64_MAX){
		time->fraction=0;
		return;
	}
	if(unlikely(!time->conv.mult||cycles>time->conv.max_delta)){
		clocksource_timebase_fold_exact(time,cycles);
		return;
	}
	add=clocksource_scale(cycles,time->conv.mult,time->fraction,
		time->conv.shift,&fraction);
	if(add>UINT64_MAX-time->nanoseconds){
		time->nanoseconds=UINT64_MAX;
		time->fraction=0;
		return;
	}
	time->nanoseconds+=add;
	time->fraction=fraction;
}

uint64_t clocksource_timebase_convert(const clocksource_timebase*time,
	uint64_t cycles,uint64_t*fraction){
	uint64_t frac=0,add;
	if(!time){
		if(fraction)*fraction=0;
		return 0;
	}
	if(time->nanoseconds==UINT64_MAX){
		if(fraction)*fraction=0;
		return UINT64_MAX;
	}
	if(!cycles){
		if(fraction)*fraction=time->fraction;
		return time->nanoseconds;
	}
	if(unlikely(!time->conv.mult||cycles>time->conv.max_delta)){
		clocksource_timebase temp=*time;
		clocksource_timebase_fold_exact(&temp,cycles);
		if(fraction)*fraction=temp.fraction;
		return temp.nanoseconds;
	}
	add=clocksource_scale(cycles,time->conv.mult,time->fraction,
		time->conv.shift,&frac);
	if(add>UINT64_MAX-time->nanoseconds){
		if(fraction)*fraction=0;
		return UINT64_MAX;
	}
	if(fraction)*fraction=frac;
	return time->nanoseconds+add;
}

void clocksource_timebase_add(clocksource_timebase*time,
	const clocksource*source,uint64_t cycles){
	if(!time||!source||!source->frequency)return;
	if(time->frequency!=source->frequency)
		clocksource_timebase_rescale(time,source->frequency);
	clocksource_timebase_fold(time,cycles);
}

uint64_t clocksource_timebase_nanoseconds(const clocksource_timebase*time){
	return time?time->nanoseconds:0;
}

static void clocksource_snapshot_store_locked(void){
	clocksource*source=active_source;
	time_snapshot=(clocksource_snapshot){
		.source=source,
		.base_cycles=active_cycles,
		.base_ns=active_time.nanoseconds,
		.base_frac=active_time.fraction,
		.mult=active_time.conv.mult,
		.max_delta=active_time.conv.max_delta,
		.mask=source?source->mask:UINT64_MAX,
		.frequency=active_time.frequency,
		.shift=active_time.conv.shift,
	};
}

static void clocksource_fold_locked(clocksource*source,uint64_t raw){
	uint64_t masked=raw&source->mask;
	uint64_t delta=clocksource_cycle_delta(active_cycles,masked,
		source->mask);
	if(delta){
		clocksource_timebase_fold(&active_time,delta);
		active_cycles+=delta;
	}
	source->anchor=active_cycles;
	source->epoch=masked;
	source->epoch_carry=active_cycles-masked;
}

static void clocksource_switch_locked(clocksource*source){
	clocksource*old=active_source;
	uint64_t raw;
	if(old==source)return;
	write_seqcount_begin(&time_seq);
	if(old)clocksource_fold_locked(old,old->read(old));
	else{
		active_time=(clocksource_timebase){0};
		active_cycles=0;
	}
	active_source=source;
	clocksource_timebase_set_conversion(&active_time,source->frequency,
		&source->conv);
	raw=source->read(source)&source->mask;
	active_cycles=raw;
	source->anchor=raw;
	source->epoch=raw;
	source->epoch_carry=0;
	clocksource_snapshot_store_locked();
	__atomic_store_n(&current_source,source,__ATOMIC_RELEASE);
	write_seqcount_end(&time_seq);
}

static void clocksource_refresh_locked(void){
	if(!active_source)return;
	write_seqcount_begin(&time_seq);
	clocksource_fold_locked(active_source,active_source->read(active_source));
	clocksource_snapshot_store_locked();
	write_seqcount_end(&time_seq);
}

static void clocksource_refresh(void){
	uintn_t flags=spinlock_lock_irqsave(&time_lock);
	clocksource_refresh_locked();
	spinlock_unlock_irqrestore(&time_lock,flags);
}

static uint64_t clocksource_elapsed_slow(void){
	uint64_t elapsed;
	uintn_t flags=spinlock_lock_irqsave(&time_lock);
	clocksource_refresh_locked();
	elapsed=active_time.nanoseconds;
	spinlock_unlock_irqrestore(&time_lock,flags);
	return elapsed;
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

static clocksource*clocksource_best_raw_locked(clocksource*exclude){
	clocksource*source,*best=NULL;
	for(source=clocksource_list;source;source=source->next){
		if(source==exclude||!source->raw_counter)continue;
		if(!best||source->rating>best->rating)best=source;
	}
	return best;
}

int clocksource_register(clocksource*source){
	clocksource*best,*raw_best;
	uint64_t raw;
	uintn_t flags;
	if(unlikely(!source||!source->name||!source->read||!source->frequency||
		source->frequency>CLOCKSOURCE_MAX_HZ))RET(EINVAL);
	if(!source->mask_bits)source->mask_bits=64;
	source->mask=source_mask(source->mask_bits);
	clocksource_calc_mult_shift(&source->conv,source->frequency,
		CLOCKSOURCE_TICK_HZ,UINT64_MAX);
	if(!source->conv.mult)RET(EINVAL);
	flags=spinlock_lock_irqsave(&time_lock);
	if(source->registered){
		spinlock_unlock_irqrestore(&time_lock,flags);
		RET(EALREADY);
	}
	raw=source->read(source)&source->mask;
	source->epoch=raw;
	source->epoch_carry=0;
	source->anchor=raw;
	source->next=clocksource_list;
	source->registered=true;
	clocksource_list=source;
	if(source->raw_counter){
		raw_best=clocksource_best_raw_locked(NULL);
		__atomic_store_n(&raw_source,raw_best,__ATOMIC_RELEASE);
	}
	best=clocksource_best_locked(NULL,current_source);
	if(best!=current_source)clocksource_switch_locked(best);
	spinlock_unlock_irqrestore(&time_lock,flags);
	log_info("clocksource: %s at %"FMT_U64" Hz",source->name,source->frequency);
	return 0;
}

int clocksource_unregister(clocksource*source){
	clocksource*best,*raw_best;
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
	if(__atomic_load_n(&raw_source,__ATOMIC_ACQUIRE)==source){
		raw_best=clocksource_best_raw_locked(NULL);
		__atomic_store_n(&raw_source,raw_best,__ATOMIC_RELEASE);
	}
	spinlock_unlock_irqrestore(&time_lock,flags);
	return 0;
}

int clocksource_set_frequency(clocksource*source,uint64_t frequency){
	clocksource_conversion conv;
	uintn_t flags;
	if(unlikely(!source||!source->registered||!frequency||
		frequency>CLOCKSOURCE_MAX_HZ))RET(EINVAL);
	clocksource_calc_mult_shift(&conv,frequency,CLOCKSOURCE_TICK_HZ,
		UINT64_MAX);
	if(!conv.mult)RET(EINVAL);
	flags=spinlock_lock_irqsave(&time_lock);
	if(!source->registered){
		spinlock_unlock_irqrestore(&time_lock,flags);
		RET(EINVAL);
	}
	if(source==active_source){
		uint64_t raw;
		write_seqcount_begin(&time_seq);
		raw=source->read(source);
		clocksource_fold_locked(source,raw);
		clocksource_timebase_set_conversion(&active_time,frequency,&conv);
		source->conv=conv;
		__atomic_store_n(&source->frequency,frequency,__ATOMIC_RELEASE);
		clocksource_snapshot_store_locked();
		write_seqcount_end(&time_seq);
	}else{
		source->conv=conv;
		__atomic_store_n(&source->frequency,frequency,__ATOMIC_RELEASE);
	}
	spinlock_unlock_irqrestore(&time_lock,flags);
	return 0;
}

clocksource*clocksource_get_current(void){
	return __atomic_load_n(&current_source,__ATOMIC_ACQUIRE);
}

uint64_t clocksource_read_counter(void){
	clocksource*source=__atomic_load_n(&raw_source,__ATOMIC_ACQUIRE);
	return source?source->read(source):0;
}

uint64_t clocksource_counter_frequency(void){
	clocksource*source=__atomic_load_n(&raw_source,__ATOMIC_ACQUIRE);
	return source?__atomic_load_n(&source->frequency,__ATOMIC_ACQUIRE):0;
}

uint64_t clocksource_read(void){
	uint64_t extended=0;
	uintn_t flags=spinlock_lock_irqsave(&time_lock);
	if(active_source){
		write_seqcount_begin(&time_seq);
		clocksource_fold_locked(active_source,
			active_source->read(active_source));
		clocksource_snapshot_store_locked();
		write_seqcount_end(&time_seq);
		extended=active_cycles;
	}
	spinlock_unlock_irqrestore(&time_lock,flags);
	return extended;
}

uint64_t clocksource_elapsed(void){
	for(;;){
		unsigned seq=read_seqcount_begin(&time_seq);
		clocksource_snapshot snap=time_snapshot;
		clocksource_timebase time;
		uint64_t raw,delta;
		if(read_seqcount_retry(&time_seq,seq))continue;
		if(!snap.source)return 0;
		raw=snap.source->read(snap.source)&snap.mask;
		if(read_seqcount_retry(&time_seq,seq))continue;
		delta=clocksource_cycle_delta(snap.base_cycles,raw,snap.mask);
		if(unlikely(delta>snap.max_delta))return clocksource_elapsed_slow();
		time=(clocksource_timebase){
			.nanoseconds=snap.base_ns,
			.fraction=snap.base_frac,
			.frequency=snap.frequency,
			.conv={
				.mult=snap.mult,
				.max_delta=snap.max_delta,
				.shift=snap.shift,
			},
		};
		return clocksource_timebase_convert(&time,delta,NULL);
	}
}

uint64_t clocksource_wrap_test(uint64_t raw1,uint64_t raw2,uint64_t mask){
	uint64_t first=raw1&mask,second=raw2&mask,carry=0;
	if(second<first)carry=mask+1;
	return second+carry;
}

uint64_t clocksource_frequency(void){
	clocksource*source=__atomic_load_n(&current_source,__ATOMIC_ACQUIRE);
	return source?__atomic_load_n(&source->frequency,__ATOMIC_ACQUIRE):0;
}

bool clocksource_is_initialized(void){
	return clocksource_get_current()!=NULL;
}

uint64_t timer_read_freq(void){
	return clocksource_is_initialized()?CLOCKSOURCE_TICK_HZ:0;
}

uint64_t timer_read_tick(void){
	return clocksource_elapsed();
}

uint64_t timer_read_nanoseconds(void){
	return clocksource_elapsed();
}

time_t timer_read_second(void){
	return (time_t)(clocksource_elapsed()/CLOCKSOURCE_TICK_HZ);
}

uint64_t timer_read_milliseconds(void){
	return clocksource_elapsed()/1000000ULL;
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
	uint64_t elapsed;
	if(unlikely(!ts))return false;
	memzero(ts,sizeof(*ts));
	if(!clocksource_is_initialized())return false;
	elapsed=clocksource_elapsed();
	ts->tv_sec=(time_t)(elapsed/CLOCKSOURCE_TICK_HZ);
	ts->tv_nsec=(int64_t)(elapsed%CLOCKSOURCE_TICK_HZ);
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
#define CLOCKEVENT_MAX_CPUS 512U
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
	return timer_read_nanoseconds();
}

static uint64_t clockevent_tick_ns(clockevent_device*event){
	if(event->tick_ns)return event->tick_ns;
	return clocksource_convert_cycles(event->tick_cycles,event->frequency,
		CLOCKEVENT_TIME_HZ);
}

void clockevent_configure(clockevent_device*event){
	clocksource_conversion conv;
	if(!event||!event->frequency||event->frequency>CLOCKSOURCE_MAX_HZ)
		return;
	if(!event->tick_cycles)
		event->tick_cycles=MAX(event->frequency/SCHED_TICK_HZ,1);
	if(!event->min_delta)event->min_delta=1;
	if(!event->max_delta)event->max_delta=UINT64_MAX;
	event->tick_ns=clocksource_convert_cycles(event->tick_cycles,
		event->frequency,CLOCKEVENT_TIME_HZ);
	clocksource_calc_mult_shift_floor(&conv,CLOCKEVENT_TIME_HZ,
		event->frequency,UINT64_MAX);
	event->arm_mult=conv.mult;
	event->arm_max_delta=conv.max_delta;
	event->arm_shift=conv.shift;
}

uint64_t clockevent_deadline_cycles(const clockevent_device*event,
	uint64_t now_ns,uint64_t at_ns){
	uint64_t delta=at_ns>now_ns?at_ns-now_ns:0;
	uint64_t cycles;
	if(unlikely(!event||!event->frequency))return 0;
	if(unlikely(!event->arm_mult||delta>event->arm_max_delta))
		return clocksource_convert_cycles(delta,CLOCKEVENT_TIME_HZ,
			event->frequency);
#if defined(__SIZEOF_INT128__)
	{
		uint128_t total=(uint128_t)delta*event->arm_mult;
		unsigned shift=event->arm_shift;
		if(shift)total+=((uint128_t)1<<shift)-1;
		total>>=shift;
		if(total>UINT64_MAX)return UINT64_MAX;
		cycles=(uint64_t)total;
	}
#else
	{
		uint64_t hi,lo,old;
		unsigned shift=event->arm_shift;
		clocksource_mul64(delta,event->arm_mult,&hi,&lo);
		if(shift){
			old=lo;
			lo+=(UINT64_C(1)<<shift)-1;
			if(lo<old)hi++;
			if(hi>>shift)return UINT64_MAX;
			cycles=(lo>>shift)|(hi<<(64-shift));
		}else{
			if(hi)return UINT64_MAX;
			cycles=lo;
		}
	}
#endif
	return cycles;
}

int clockevent_arm(clockevent_device*event,clockevent_cpu*state,
	uint64_t now,uint64_t at){
	uint64_t cycles=clockevent_deadline_cycles(event,now,at);
	state->armed_at=at;
	return event->set_next_event(MIN(MAX(cycles,event->min_delta),
		event->max_delta),event);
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
	clocksource_refresh();
	sched_wake_expired();
	sched_tick();
}

int clockevent_register(clockevent_device*event){
	clockevent_device*old;
	if(unlikely(!event||!event->name||event->irq>=IRQ_COUNT||!event->frequency||
		event->frequency>CLOCKSOURCE_MAX_HZ||!event->set_next_event))RET(EINVAL);
	clockevent_configure(event);
	if(!event->arm_mult)RET(EINVAL);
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

/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<string.h>
#include<time.h>
#include<sys/time.h>
#include<sys/timex.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/security/security.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/time/rtc.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include"syscall-time-private.h"

#define NSEC_PER_SEC UINT64_C(1000000000)
#define USEC_PER_SEC UINT64_C(1000000)
#define NSEC_PER_USEC UINT64_C(1000)
#define NTP_SCALE_SHIFT 16
#define NTP_MAX_FREQ_SCALED INT64_C(32768000)
#define NTP_MAX_PHASE_NS INT64_C(500000000)
#define NTP_PHASE_LIMIT_USEC INT64_C(16000000)
#define NTP_SLEW_PPM INT64_C(500)
#define NTP_MAX_TIMECONST INT64_C(10)
#define NTP_MAX_TAI_OFFSET INT64_C(100000)
#define NTP_DEFAULT_TICK_USEC INT64_C(10000)

typedef enum realtime_source{
	REALTIME_SOURCE_FALLBACK,
	REALTIME_SOURCE_RTC,
	REALTIME_SOURCE_NTP,
	REALTIME_SOURCE_USER,
}realtime_source;

typedef struct realtime_clock_state{
	timespec base;
	uint64_t anchor_tick;
	uint64_t frequency_hz;
	int64_t frequency_scaled_ppm;
	int64_t phase_ns;
	int64_t maxerror;
	int64_t esterror;
	int64_t time_constant;
	int64_t tick_usec;
	int32_t status;
	int32_t tai;
	bool nanoseconds;
	bool anchored;
	realtime_source source;
}realtime_clock_state;

static spinlock realtime_lock=spinlock_initiator;
/* Serialize steps through the RTC write, which may sleep. */
static mutex realtime_step_lock=mutex_initiator("realtime-step");
static struct timezone realtime_timezone;
#ifdef CONFIG_FULL_SELFTEST
static void(*realtime_ensure_hook)(void*);
static void*realtime_ensure_hook_arg;
static void(*realtime_read_hook)(void*);
static void*realtime_read_hook_arg;
#endif
static realtime_clock_state realtime={
	.tick_usec=NTP_DEFAULT_TICK_USEC,
	/* Linux starts the discipline in microsecond mode until ADJ_NANO. */
	.status=STA_UNSYNC,
	.nanoseconds=false,
};
#ifdef CONFIG_FULL_SELFTEST
static realtime_clock_state realtime_saved;
#endif

static void timespec_normalize(timespec*time){
	while(time->tv_nsec>=INT64_C(1000000000)){
		time->tv_sec++;
		time->tv_nsec-=INT64_C(1000000000);
	}
	while(time->tv_nsec<0){
		time->tv_sec--;
		time->tv_nsec+=INT64_C(1000000000);
	}
}

bool realtime_time_valid(const timespec*time){
	return time&&time->tv_sec>=0&&
		time->tv_sec<SYSCALL_TIME_SETTOD_SEC_MAX&&
		time->tv_nsec>=0&&time->tv_nsec<NSEC_PER_SEC;
}

static void timespec_add_ns(timespec*time,int64_t nanoseconds){
	time->tv_sec+=nanoseconds/INT64_C(1000000000);
	time->tv_nsec+=nanoseconds%INT64_C(1000000000);
	timespec_normalize(time);
}

static int64_t saturating_add_i64(int64_t left,int64_t right){
	if(right>0&&left>INT64_MAX-right)return INT64_MAX;
	if(right<0&&left<INT64_MIN-right)return INT64_MIN;
	return left+right;
}

static uint64_t fraction_nanoseconds(uint64_t remainder,uint64_t divisor){
	if(!divisor)return 0;
	if(remainder<=UINT64_MAX/NSEC_PER_SEC)
		return remainder*NSEC_PER_SEC/divisor;
	/* This branch is only relevant to clock rates above 18 GHz. */
	return remainder/(divisor/NSEC_PER_SEC?:1);
}

static int elapsed_nominal_ns(
	uint64_t ticks,uint64_t frequency,int64_t*result
){
	uint64_t seconds,remainder,nanoseconds;
	if(!frequency)RET(EINVAL);
	seconds=ticks/frequency;
	remainder=ticks%frequency;
	if(seconds>(uint64_t)INT64_MAX/NSEC_PER_SEC)RET(EOVERFLOW);
	nanoseconds=seconds*NSEC_PER_SEC+
		fraction_nanoseconds(remainder,frequency);
	if(nanoseconds>(uint64_t)INT64_MAX)RET(EOVERFLOW);
	*result=(int64_t)nanoseconds;
	return 0;
}

static int64_t realtime_elapsed_ns(
	uint64_t ticks,uint64_t frequency,int64_t scaled_ppm
){
	const int64_t divisor=INT64_C(1000000)<<NTP_SCALE_SHIFT;
	int64_t elapsed,quotient,remainder,adjustment;
	if(elapsed_nominal_ns(ticks,frequency,&elapsed)!=0)return INT64_MAX;
	quotient=elapsed/divisor;
	remainder=elapsed%divisor;
	adjustment=quotient*scaled_ppm+remainder*scaled_ppm/divisor;
	return saturating_add_i64(elapsed,adjustment);
}

static int64_t realtime_phase_applied(uint64_t ticks,uint64_t frequency){
	int64_t elapsed,limit;
	int64_t phase=realtime.phase_ns;
	if(!frequency||!phase)return 0;
	if(elapsed_nominal_ns(ticks,frequency,&elapsed)!=0)limit=INT64_MAX;
	else limit=(elapsed/(int64_t)USEC_PER_SEC)*NTP_SLEW_PPM+
		(elapsed%(int64_t)USEC_PER_SEC)*NTP_SLEW_PPM/(int64_t)USEC_PER_SEC;
	if(phase>0)return phase>limit?limit:phase;
	return phase<-limit?-limit:phase;
}

static void realtime_sample_locked(
	uint64_t now,timespec*result,int64_t*phase_applied
){
	uint64_t elapsed=now>=realtime.anchor_tick?now-realtime.anchor_tick:0;
	int64_t phase=realtime_phase_applied(elapsed,realtime.frequency_hz);
	*result=realtime.base;
	timespec_add_ns(result,realtime_elapsed_ns(
		elapsed,realtime.frequency_hz,realtime.frequency_scaled_ppm
	));
	timespec_add_ns(result,phase);
	if(phase_applied)*phase_applied=phase;
}

static void realtime_rebase_locked(uint64_t now){
	timespec current;
	int64_t applied;
	realtime_sample_locked(now,&current,&applied);
	realtime.base=current;
	realtime.anchor_tick=now;
	realtime.phase_ns-=applied;
}

static int realtime_ensure(void){
	timespec initial;
	uint64_t tick,frequency;
	int result;
	realtime_source read_source=REALTIME_SOURCE_FALLBACK;
	spinlock_lock(&realtime_lock);
	if(realtime.anchored){
		spinlock_unlock(&realtime_lock);
		return 0;
	}
	spinlock_unlock(&realtime_lock);
	frequency=timer_read_freq();
	if(!frequency)RET(ENODEV);
	result=rtc_read_time(&initial);
	if(result==ENODEV||result==ENODATA)
		initial=(timespec){0};
	else if(result)return result;
	else read_source=REALTIME_SOURCE_RTC;
	if(read_source==REALTIME_SOURCE_RTC&&!realtime_time_valid(&initial))
		RET(EINVAL);
	tick=timer_read_tick();
#ifdef CONFIG_FULL_SELFTEST
	if(realtime_ensure_hook)realtime_ensure_hook(realtime_ensure_hook_arg);
#endif
	spinlock_lock(&realtime_lock);
	if(!realtime.anchored){
		realtime.base=initial;
		realtime.anchor_tick=tick;
		realtime.frequency_hz=frequency;
		realtime.anchored=true;
		realtime.source=read_source;
	}
	spinlock_unlock(&realtime_lock);
	return 0;
}

void syscall_time_resync(const timespec*value,uint64_t tick){
	uint64_t frequency=timer_read_freq();
	bool changed=false;
	if(!value||!frequency||!realtime_time_valid(value))return;
	spinlock_lock(&realtime_lock);
	if(!realtime.anchored||realtime.source==REALTIME_SOURCE_FALLBACK){
		realtime.base=*value;
		realtime.anchor_tick=tick?tick:timer_read_tick();
		realtime.frequency_hz=frequency;
		realtime.phase_ns=0;
		realtime.anchored=true;
		realtime.source=REALTIME_SOURCE_RTC;
		changed=true;
	}
	spinlock_unlock(&realtime_lock);
	if(changed)timerfd_clock_was_set();
}

bool syscall_time_rtc_owns_clock(void){
	bool owns;
	spinlock_lock(&realtime_lock);
	owns=realtime.source==REALTIME_SOURCE_RTC;
	spinlock_unlock(&realtime_lock);
	return owns;
}

int syscall_time_read(timespec*result){
	int r;
	if(unlikely(!result))RET(EINVAL);
	if((r=realtime_ensure())!=0)return r;
#ifdef CONFIG_FULL_SELFTEST
	if(realtime_read_hook)realtime_read_hook(realtime_read_hook_arg);
#endif
	spinlock_lock(&realtime_lock);
	realtime_sample_locked(timer_read_tick(),result,NULL);
	spinlock_unlock(&realtime_lock);
	return 0;
}

int kernel_clock_gettime(clockid_t clock,timespec*result){
	if(!result)return EINVAL;
	switch(clock){
		case CLOCK_REALTIME:return syscall_time_read(result);
		case CLOCK_MONOTONIC:
		case CLOCK_BOOTTIME:return timer_read_timespec(result)?0:ENODEV;
		default:return EINVAL;
	}
}

static void realtime_sync_rtc(const timespec*value){
	/* The system clock has already changed, even if the RTC write fails. */
	int r=rtc_set_time(value);
	if(!r)return;
	rtc_ipcbus_time_notify(NULL);
	if(r!=ENODEV&&r!=ENOTSUP)
		log_warn("cannot store the time in the real-time clock: %s",strerror(r));
}

int syscall_time_set(const timespec*value){
	uint64_t frequency;
	int r;
	if(unlikely(!realtime_time_valid(value)))RET(EINVAL);
	if((r=security_settime()))return r;
	frequency=timer_read_freq();
	if(unlikely(!frequency))RET(ENODEV);
	mutex_lock_uninterruptible(&realtime_step_lock);
	spinlock_lock(&realtime_lock);
	realtime.base=*value;
	realtime.anchor_tick=timer_read_tick();
	realtime.frequency_hz=frequency;
	realtime.phase_ns=0;
	realtime.anchored=true;
	realtime.source=REALTIME_SOURCE_USER;
	spinlock_unlock(&realtime_lock);
	timerfd_clock_was_set();
	realtime_sync_rtc(value);
	mutex_unlock(&realtime_step_lock);
	return 0;
}

#ifdef CONFIG_FULL_SELFTEST
void syscall_time_test_state_save(void){
	spinlock_lock(&realtime_lock);
	realtime_saved=realtime;
	spinlock_unlock(&realtime_lock);
}

void syscall_time_test_state_restore(void){
	spinlock_lock(&realtime_lock);
	realtime=realtime_saved;
	spinlock_unlock(&realtime_lock);
}

void syscall_time_test_clear_state(void){
	spinlock_lock(&realtime_lock);
	memzero(&realtime,sizeof(realtime));
	realtime.tick_usec=NTP_DEFAULT_TICK_USEC;
	realtime.status=STA_UNSYNC;
	spinlock_unlock(&realtime_lock);
}

void syscall_time_test_set_ensure_hook(void(*hook)(void*),void*arg){
	spinlock_lock(&realtime_lock);
	realtime_ensure_hook=hook;
	realtime_ensure_hook_arg=arg;
	spinlock_unlock(&realtime_lock);
}

void syscall_time_test_set_read_hook(void(*hook)(void*),void*arg){
	spinlock_lock(&realtime_lock);
	realtime_read_hook=hook;
	realtime_read_hook_arg=arg;
	spinlock_unlock(&realtime_lock);
}
#endif

int syscall_time_resolution(clockid_t clock,timespec*result){
	uint64_t frequency,nanoseconds;
	if(clock!=CLOCK_REALTIME&&clock!=CLOCK_MONOTONIC&&clock!=CLOCK_BOOTTIME)
		RET(EINVAL);
	frequency=timer_read_freq();
	if(!frequency)RET(ENODEV);
	nanoseconds=(NSEC_PER_SEC+frequency-1)/frequency;
	if(!nanoseconds)nanoseconds=1;
	if(result){
		result->tv_sec=(time_t)(nanoseconds/NSEC_PER_SEC);
		result->tv_nsec=(int64_t)(nanoseconds%NSEC_PER_SEC);
	}
	return 0;
}

static int realtime_state_code(int status){
	if(status&(STA_UNSYNC|STA_CLOCKERR))return TIME_ERROR;
	if(status&STA_INS)return TIME_INS;
	if(status&STA_DEL)return TIME_DEL;
	return TIME_OK;
}

static int64_t realtime_precision_locked(void){
	uint64_t resolution;
	if(!realtime.frequency_hz)return 1;
	resolution=(NSEC_PER_SEC+realtime.frequency_hz-1)/realtime.frequency_hz;
	if(!resolution)resolution=1;
	return realtime.nanoseconds?(int64_t)resolution:
		(int64_t)((resolution+NSEC_PER_USEC-1)/NSEC_PER_USEC);
}

static int realtime_validate_request(
	const time_discipline_request*request,bool nanoseconds
){
	uint32_t modes=request->modes;
	const uint32_t valid=ADJ_OFFSET|ADJ_FREQUENCY|ADJ_MAXERROR|ADJ_ESTERROR|
		ADJ_STATUS|ADJ_TIMECONST|ADJ_TAI|ADJ_SETOFFSET|ADJ_MICRO|ADJ_NANO|
		ADJ_TICK;
	int64_t factor=nanoseconds?1:(int64_t)NSEC_PER_USEC;
	if(modes==ADJ_OFFSET_SS_READ)return 0;
	if(modes==ADJ_OFFSET_SINGLESHOT){
		/* The legacy adjtime operation is always expressed in microseconds. */
		return request->offset>NTP_MAX_PHASE_NS/(int64_t)NSEC_PER_USEC||
			request->offset<-NTP_MAX_PHASE_NS/(int64_t)NSEC_PER_USEC?EINVAL:0;
	}
	if(modes&~valid)RET(EINVAL);
	if((modes&ADJ_NANO)&&(modes&ADJ_MICRO))RET(EINVAL);
	if((modes&ADJ_OFFSET)&&(modes&ADJ_SETOFFSET))RET(EINVAL);
	if((modes&ADJ_FREQUENCY)&&(
		request->freq>NTP_MAX_FREQ_SCALED||request->freq<-NTP_MAX_FREQ_SCALED
	))RET(EINVAL);
	if((modes&ADJ_OFFSET)){
		if(request->offset>NTP_MAX_PHASE_NS/factor||request->offset<-NTP_MAX_PHASE_NS/factor)RET(EINVAL);
	}
	if((modes&ADJ_MAXERROR)&&request->maxerror<0)RET(EINVAL);
	if((modes&ADJ_ESTERROR)&&request->esterror<0)RET(EINVAL);
	if((modes&ADJ_TIMECONST)&&(
		request->constant<0||request->constant>NTP_MAX_TIMECONST
	))RET(EINVAL);
	/* Linux takes the ADJ_TAI input from timex.constant; timex.tai is output. */
	if((modes&ADJ_TAI)&&(
		request->constant<0||request->constant>NTP_MAX_TAI_OFFSET
	))RET(EINVAL);
	if((modes&ADJ_TICK)&&(request->tick<9000||request->tick>11000))RET(EINVAL);
	if(modes&ADJ_SETOFFSET){
		bool setoffset_nanoseconds=has_bit(modes,ADJ_NANO);
		int64_t unit=setoffset_nanoseconds?
			INT64_C(1000000000):INT64_C(1000000);
		int64_t setoffset_factor=setoffset_nanoseconds?
			1:(int64_t)NSEC_PER_USEC;
		if(request->time_subsec<0||request->time_subsec>=unit)RET(EINVAL);
		if(request->time_sec>INT64_MAX/(int64_t)NSEC_PER_SEC||request->time_sec<INT64_MIN/(int64_t)NSEC_PER_SEC)RET(EOVERFLOW);
		{
			int64_t seconds=request->time_sec*(int64_t)NSEC_PER_SEC;
			int64_t subsec=request->time_subsec*setoffset_factor;
			if((subsec>0&&seconds>INT64_MAX-subsec)||(subsec<0&&seconds<INT64_MIN-subsec))RET(EOVERFLOW);
		}
	}
	return 0;
}

static void realtime_fill_request_locked(
	time_discipline_request*request,const timespec*now
){
	request->offset=realtime.nanoseconds?realtime.phase_ns:
		realtime.phase_ns/(int64_t)NSEC_PER_USEC;
	request->freq=realtime.frequency_scaled_ppm;
	request->maxerror=realtime.maxerror;
	request->esterror=realtime.esterror;
	request->status=(realtime.status&~STA_NANO)|
		(realtime.nanoseconds?STA_NANO:0);
	request->constant=realtime.time_constant;
	request->time_sec=now->tv_sec;
	request->time_subsec=realtime.nanoseconds?now->tv_nsec:
		now->tv_nsec/(int64_t)NSEC_PER_USEC;
	request->tick=realtime.tick_usec;
	request->tai=realtime.tai;
}

int syscall_time_adjust(time_discipline_request*request){
	uint32_t modes;
	uint64_t now;
	bool nano,step;
	int r,state;
	int64_t offset_ns=0,legacy_offset=0;
	timespec current;
	if(unlikely(!request))RET(EINVAL);
	if(request->modes&&(r=security_settime()))return -r;
	if((r=realtime_ensure())!=0)return -r;
	modes=request->modes;
	step=has_bit(modes,ADJ_SETOFFSET);
	if(step)mutex_lock_uninterruptible(&realtime_step_lock);
	spinlock_lock(&realtime_lock);
	nano=(modes&ADJ_NANO)?true:(modes&ADJ_MICRO)?false:realtime.nanoseconds;
	if((r=realtime_validate_request(request,nano))!=0){
		spinlock_unlock(&realtime_lock);
		if(step)mutex_unlock(&realtime_step_lock);
		return -r;
	}
	now=timer_read_tick();
	realtime_rebase_locked(now);
	if(modes==ADJ_OFFSET_SS_READ){
		legacy_offset=realtime.phase_ns/(int64_t)NSEC_PER_USEC;
	}else{
		if(modes&ADJ_NANO)realtime.nanoseconds=true;
		if(modes&ADJ_MICRO)realtime.nanoseconds=false;
		if(modes&ADJ_FREQUENCY)
			realtime.frequency_scaled_ppm=request->freq;
		if(modes&ADJ_MAXERROR)
			realtime.maxerror=MIN(request->maxerror,NTP_PHASE_LIMIT_USEC);
		if(modes&ADJ_ESTERROR)
			realtime.esterror=MIN(request->esterror,NTP_PHASE_LIMIT_USEC);
		if(modes&ADJ_TIMECONST){
			realtime.time_constant=request->constant+
				(realtime.nanoseconds?0:4);
			if(realtime.time_constant>NTP_MAX_TIMECONST)
				realtime.time_constant=NTP_MAX_TIMECONST;
		}
		if(modes&ADJ_TICK)realtime.tick_usec=request->tick;
		if(modes&ADJ_TAI)realtime.tai=(int32_t)request->constant;
		if(modes&ADJ_STATUS){
			realtime.status=(request->status&~STA_RONLY)|
				(realtime.nanoseconds?STA_NANO:0);
		}
		if(modes==ADJ_OFFSET_SINGLESHOT){
			legacy_offset=realtime.phase_ns/(int64_t)NSEC_PER_USEC;
			realtime.phase_ns=request->offset*(int64_t)NSEC_PER_USEC;
			realtime.source=REALTIME_SOURCE_NTP;
		}else if(modes&ADJ_OFFSET){
			offset_ns=request->offset*(nano?1:(int64_t)NSEC_PER_USEC);
			realtime.phase_ns=offset_ns;
			realtime.source=REALTIME_SOURCE_NTP;
		}
		if(step){
			bool setoffset_nanoseconds=has_bit(modes,ADJ_NANO);
			offset_ns=request->time_sec*(int64_t)NSEC_PER_SEC+
				request->time_subsec*(setoffset_nanoseconds?1:(int64_t)NSEC_PER_USEC);
			timespec_add_ns(&realtime.base,offset_ns);
			realtime.source=REALTIME_SOURCE_USER;
		}
	}
	realtime_sample_locked(now,&current,NULL);
	realtime_fill_request_locked(request,&current);
	if(modes==ADJ_OFFSET_SINGLESHOT||modes==ADJ_OFFSET_SS_READ)request->offset=legacy_offset;
	state=realtime_state_code(realtime.status);
	spinlock_unlock(&realtime_lock);
	if(step){
		timerfd_clock_was_set();
		realtime_sync_rtc(&current);
		mutex_unlock(&realtime_step_lock);
	}
	return state;
}

void syscall_time_get_timezone(struct timezone*zone){
	if(!zone)return;
	spinlock_lock(&realtime_lock);
	*zone=realtime_timezone;
	spinlock_unlock(&realtime_lock);
}

void syscall_time_set_timezone(const struct timezone*zone){
	if(!zone)return;
	spinlock_lock(&realtime_lock);
	realtime_timezone=*zone;
	spinlock_unlock(&realtime_lock);
}

int64_t syscall_time_precision(void){
	int64_t precision;
	spinlock_lock(&realtime_lock);
	precision=realtime_precision_locked();
	spinlock_unlock(&realtime_lock);
	return precision;
}

int32_t syscall_time_tai(void){
	int32_t tai;
	spinlock_lock(&realtime_lock);
	tai=realtime.tai;
	spinlock_unlock(&realtime_lock);
	return tai;
}

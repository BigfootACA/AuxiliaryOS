/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "rtc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/time/rtc.h>

typedef struct rtc_state{
	device*dev;
	rtc_ops ops;
	timespec base;
	uint64_t tick;
	uint64_t freq;
	uint64_t alarm_events;
	bool anchored;
}rtc_state;

static spinlock rtc_lock=spinlock_initiator;
static rtc_state rtc;

int rtc_register_ops(device*dev,const rtc_ops*ops){
	int r;
	uint64_t before,after,freq;
	timespec base={0};
	bool anchored=false;
	if(unlikely(!dev||!ops||!ops->read_time))RET(EINVAL);
	before=timer_read_tick();
	r=ops->read_time(dev,&base);
	after=timer_read_tick();
	if(unlikely(r!=0&&r!=ENODATA))return r;
	if(unlikely(!r&&(base.tv_nsec<0||base.tv_nsec>=1000000000L)))RET(EINVAL);
	freq=timer_read_freq();
	if(!r&&freq>0&&after>=before)anchored=true;
	spinlock_lock(&rtc_lock);
	if(rtc.ops.read_time){
		spinlock_unlock(&rtc_lock);
		RET(EEXIST);
	}
	rtc.dev=dev;
	rtc.ops=*ops;
	rtc.base=base;
	rtc.freq=freq;
	rtc.tick=before+(after-before)/2;
	rtc.anchored=anchored;
	spinlock_unlock(&rtc_lock);
	log_info("registered realtime clock %s",dev->id);
	RET(0);
}

int rtc_register(device*dev,rtc_read_fn read){
	rtc_ops ops={.read_time=read};
	return rtc_register_ops(dev,&ops);
}

int rtc_unregister(device*dev){
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&rtc_lock);
	if(rtc.dev!=dev){
		spinlock_unlock(&rtc_lock);
		RET(ENOENT);
	}
	memzero(&rtc,sizeof(rtc));
	spinlock_unlock(&rtc_lock);
	return 0;
}

int rtc_read_time(timespec*time){
	rtc_state state;
	uint64_t now,delta;
	#if defined(HAVE_uint128_t)
	uint128_t nsec;
	#else
	uint64_t nsec;
	#endif
	if(unlikely(!time))RET(EINVAL);
	spinlock_lock(&rtc_lock);
	state=rtc;
	spinlock_unlock(&rtc_lock);
	if(unlikely(!state.ops.read_time))RET(ENODEV);
	if(!state.anchored)return state.ops.read_time(state.dev,time);
	now=timer_read_tick();
	if(unlikely(now<state.tick))return state.ops.read_time(state.dev,time);
	delta=now-state.tick;
	#if defined(HAVE_uint128_t)
	nsec=(uint128_t)(delta%state.freq)*1000000000ULL/state.freq;
	#else
	nsec=(delta%state.freq)*1000000000ULL/state.freq;
	#endif
	time->tv_sec=state.base.tv_sec+(time_t)(delta/state.freq);
	time->tv_nsec=state.base.tv_nsec+(int64_t)nsec;
	if(time->tv_nsec>=1000000000L){
		time->tv_sec++;
		time->tv_nsec-=1000000000L;
	}
	RET(0);
}

int rtc_set_time(const timespec*time){
	rtc_state state;
	timespec actual;
	uint64_t before,after,freq;
	int r;
	if(unlikely(!time||time->tv_nsec<0||time->tv_nsec>=1000000000L))
		RET(EINVAL);
	spinlock_lock(&rtc_lock);
	state=rtc;
	spinlock_unlock(&rtc_lock);
	if(unlikely(!state.ops.read_time))RET(ENODEV);
	if(!state.ops.set_time)RET(ENOTSUP);
	if((r=state.ops.set_time(state.dev,time))!=0)return r;
	before=timer_read_tick();
	r=state.ops.read_time(state.dev,&actual);
	after=timer_read_tick();
	if(r)actual=*time;
	freq=timer_read_freq();
	spinlock_lock(&rtc_lock);
	if(rtc.dev==state.dev){
		rtc.base=actual,rtc.tick=r?after:before+(after-before)/2,rtc.freq=freq;
		rtc.anchored=freq>0&&after>=before;
	}
	spinlock_unlock(&rtc_lock);
	return 0;
}

int rtc_read_alarm(rtc_alarm*alarm){
	rtc_state state;
	if(unlikely(!alarm))RET(EINVAL);
	spinlock_lock(&rtc_lock);
	state=rtc;
	spinlock_unlock(&rtc_lock);
	if(!state.ops.read_time)RET(ENODEV);
	if(!state.ops.read_alarm)RET(ENOTSUP);
	return state.ops.read_alarm(state.dev,alarm);
}

int rtc_set_alarm(const rtc_alarm*alarm){
	rtc_state state;
	if(unlikely(!alarm||alarm->time.tv_nsec<0||alarm->time.tv_nsec>=1000000000L))RET(EINVAL);
	spinlock_lock(&rtc_lock);
	state=rtc;
	spinlock_unlock(&rtc_lock);
	if(!state.ops.read_time)RET(ENODEV);
	if(!state.ops.set_alarm)RET(ENOTSUP);
	return state.ops.set_alarm(state.dev,alarm);
}

int rtc_alarm_enable(bool enable){
	rtc_state state;
	spinlock_lock(&rtc_lock);
	state=rtc;
	spinlock_unlock(&rtc_lock);
	if(!state.ops.read_time)RET(ENODEV);
	if(!state.ops.alarm_enable)RET(ENOTSUP);
	return state.ops.alarm_enable(state.dev,enable);
}

void rtc_alarm_notify(device*dev){
	spinlock_lock(&rtc_lock);
	if(rtc.dev==dev)rtc.alarm_events++;
	spinlock_unlock(&rtc_lock);
}

uint64_t rtc_alarm_events(void){
	uint64_t events;
	spinlock_lock(&rtc_lock);
	events=rtc.alarm_events;
	spinlock_unlock(&rtc_lock);
	return events;
}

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
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/timer.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/rtc.h>

typedef struct rtc_state{
	device*dev;
	rtc_read_fn read;
	timespec base;
	uint64_t tick;
	uint64_t freq;
	bool anchored;
}rtc_state;

static spinlock rtc_lock=spinlock_initiator;
static rtc_state rtc;

int rtc_register(device*dev,rtc_read_fn read){
	int r;
	uint64_t before,after,freq;
	timespec base;
	bool anchored=false;
	if(unlikely(!dev||!read))RET(EINVAL);
	before=timer_read_tick();
	r=read(dev,&base);
	after=timer_read_tick();
	if(unlikely(r!=0))return r;
	if(unlikely(base.tv_nsec<0||base.tv_nsec>=1000000000L))RET(EINVAL);
	freq=timer_read_freq();
	if(freq>0&&after>=before)anchored=true;
	spinlock_lock(&rtc_lock);
	if(rtc.read){
		spinlock_unlock(&rtc_lock);
		RET(EEXIST);
	}
	rtc.dev=dev;
	rtc.read=read;
	rtc.base=base;
	rtc.freq=freq;
	rtc.tick=before+(after-before)/2;
	rtc.anchored=anchored;
	spinlock_unlock(&rtc_lock);
	log_info("registered realtime clock %s",dev->id);
	RET(0);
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
	if(unlikely(!state.read))RET(ENODEV);
	if(!state.anchored)return state.read(state.dev,time);
	now=timer_read_tick();
	if(unlikely(now<state.tick))return state.read(state.dev,time);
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

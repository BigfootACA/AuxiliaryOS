/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 CPU Timer implements
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<stdbool.h>
#include<limits.h>
#include<time.h>
#include<readable.h>
#include<platform.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/timer.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/mmio.h>

static bool arm_timer_initialized=false;
static uint64_t timer_start=0;

uint64_t timer_read_freq(void){
	if(!arm_timer_initialized)return 0;
	return arm_read_cntfrq();
}

uint64_t timer_read_tick(void){
	if(!arm_timer_initialized)return 0;
	uint64_t now=arm_read_cntpct();
	if(now<timer_start)return 0;
	return now-timer_start;
}

time_t timer_read_second(void){
	if(!arm_timer_initialized)return 0;
	uint64_t freq=timer_read_freq();
	if(freq<=0)return 0;
	// timer_read_tick() already subtracts timer_start
	return timer_read_tick()/freq;
}

uint64_t timer_read_milliseconds(void){
	if(!arm_timer_initialized)return 0;
	uint64_t freq=timer_read_freq()/1000;
	if(freq<=0)return 0;
	// timer_read_tick() already subtracts timer_start
	return timer_read_tick()/freq;
}

bool timer_read_timespec(timespec*ts){
	if(unlikely(!ts))return false;
	memzero(ts,sizeof(timespec));
	if(!arm_timer_initialized)return false;
	uint64_t freq=timer_read_freq()/1000000;
	if(freq<=0)return 0;
	uint64_t tick=timer_read_tick();
	ts->usec=tick/freq%1000000;
	ts->sec=tick/freq/1000000;
	return true;
}

bool timer_is_initialized(void){
	return arm_timer_initialized;
}

void arm_timer_init(void){
	char buff[64];
	if(arm_timer_initialized)return;
	arm_timer_initialized=true;
	uint64_t n=timer_read_freq();
	timer_start=timer_read_tick();
	log_info(
		"arm64 timer frequency: %s",
		readable_float_hz(buff,n)
	);
}

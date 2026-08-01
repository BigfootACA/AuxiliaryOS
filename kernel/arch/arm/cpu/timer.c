/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7 Generic Timer implementation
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
#include<kernel/task.h>
#include<kernel/irq.h>
#include<kernel/sections.h>
#include<kernel/mmio.h>

// how many scheduling ticks a second
#define TIMER_HZ 100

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
	return timer_read_tick()/freq;
}

uint64_t timer_read_milliseconds(void){
	if(!arm_timer_initialized)return 0;
	uint64_t freq=timer_read_freq();
	if(freq<=0)return 0;
	uint64_t tick=timer_read_tick();
	return (tick/freq)*1000+(tick%freq)*1000/freq;
}

bool timer_read_timespec(timespec*ts){
	if(unlikely(!ts))return false;
	memzero(ts,sizeof(timespec));
	if(!arm_timer_initialized)return false;
	uint64_t freq=timer_read_freq();
	if(freq<=0)return 0;
	uint64_t tick=timer_read_tick();
	ts->tv_sec=(time_t)(tick/freq);
	ts->tv_nsec=(int64_t)((tick%freq)*1000000000ULL/freq);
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
	timer_start=arm_read_cntpct();
	log_info(
		"arm timer frequency: %s",
		readable_float_hz(buff,n)
	);
}

/* ARM Generic Timer virtual PPI. */
#define ARM_TIMER_IRQ 27

static uint32_t tick_interval=0;

static void arm_timer_rearm(void){
	arm_write_cntv_tval(tick_interval);
	arm_write_cntv_ctl(1);
}

static bool arm_timer_irq(unsigned irq,void*arg){
	(void)irq;
	(void)arg;
	arm_timer_rearm();
	sched_tick();
	return true;
}

void arch_timer_irq_init(void){
	if(unlikely(!arm_timer_initialized))return;
	if(unlikely(!irq_is_ready()))return;
	if(tick_interval==0){
		uint64_t freq=arm_read_cntfrq();
		if(unlikely(freq==0))return;
		tick_interval=(uint32_t)(freq/TIMER_HZ);
		if(tick_interval==0)tick_interval=1;
		if(irq_register(
			ARM_TIMER_IRQ,arm_timer_irq,NULL,"arm-timer"
		)!=0)return;
		log_info(
			"scheduling tick at %d Hz (%"FMT_U32" ticks)",
			TIMER_HZ,tick_interval
		);
	}
	arm_timer_rearm();
	irq_enable(ARM_TIMER_IRQ);
}

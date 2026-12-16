/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/time/rtc.h>
#include<kernel/core/irq.h>
#include<kernel/power/suspend.h>
#include<platform.h>

#define PL031_DR 0x00U
#define PL031_MR 0x04U
#define PL031_LR 0x08U
#define PL031_CR 0x0CU
#define PL031_IMSC 0x10U
#define PL031_RIS 0x14U
#define PL031_MIS 0x18U
#define PL031_ICR 0x1CU
#define PL031_ENABLE BIT(0)
#define PL031_ALARM BIT(0)
#define PL031_REGISTER_SIZE 0x20U

typedef struct pl031_state{
	void*base;
	device*dev;
	spinlock lock;
	unsigned irq;
	bool irq_registered;
	bool rtc_registered;
	bool pending;
	wake_source*wake;
}pl031_state;

static int pl031_read(device*dev,timespec*time){
	pl031_state*state;
	if(unlikely(!dev||!(state=dev->data)||!state->base||!time))RET(EINVAL);
	time->tv_sec=(time_t)mmio_read32(state->base+PL031_DR);
	time->tv_nsec=0;
	RET(0);
}

static bool pl031_time_valid(const timespec*time){
	return time&&time->tv_sec>=0&&(uint64_t)time->tv_sec<=UINT32_MAX&&time->tv_nsec>=0&&time->tv_nsec<1000000000;
}

static int pl031_set_time(device*dev,const timespec*time){
	pl031_state*state=dev?dev->data:NULL;
	if(!state||!state->base||!time)return EINVAL;
	if(!pl031_time_valid(time))return ERANGE;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	mmio_write32(state->base+PL031_LR,(uint32_t)time->tv_sec);
	spinlock_unlock_irqrestore(&state->lock,flags);
	return 0;
}

static void pl031_alarm_enable_locked(pl031_state*state,bool enable){
	uint32_t mask=mmio_read32(state->base+PL031_IMSC)&~PL031_ALARM;
	mmio_write32(state->base+PL031_ICR,PL031_ALARM);
	if(enable)mask|=PL031_ALARM;
	else state->pending=false;
	mmio_write32(state->base+PL031_IMSC,mask);
	wake_source_arm_irq(state->wake,enable);
}

static int pl031_alarm_enable(device*dev,bool enable){
	pl031_state*state=dev?dev->data:NULL;
	if(!state||!state->base)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	pl031_alarm_enable_locked(state,enable);
	spinlock_unlock_irqrestore(&state->lock,flags);
	return 0;
}

static int pl031_read_alarm(device*dev,rtc_alarm*alarm){
	pl031_state*state=dev?dev->data:NULL;
	if(!state||!state->base||!alarm)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	alarm->time=(timespec){.tv_sec=mmio_read32(state->base+PL031_MR),.tv_nsec=0};
	alarm->enabled=!!(mmio_read32(state->base+PL031_IMSC)&PL031_ALARM);
	alarm->pending=state->pending||!!(mmio_read32(state->base+PL031_RIS)&PL031_ALARM);
	spinlock_unlock_irqrestore(&state->lock,flags);
	return 0;
}

static int pl031_set_alarm(device*dev,const rtc_alarm*alarm){
	pl031_state*state=dev?dev->data:NULL;
	if(!state||!state->base||!alarm)return EINVAL;
	if(!pl031_time_valid(&alarm->time))return ERANGE;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	uint32_t mask=mmio_read32(state->base+PL031_IMSC)&~PL031_ALARM;
	mmio_write32(state->base+PL031_IMSC,mask);
	mmio_write32(state->base+PL031_MR,(uint32_t)alarm->time.tv_sec);
	pl031_alarm_enable_locked(state,alarm->enabled);
	spinlock_unlock_irqrestore(&state->lock,flags);
	return 0;
}

static bool pl031_alarm_irq_locked(pl031_state*state,bool pending,
	rtc_alarm_event*event){
	if(!pending)return false;
	state->pending=true;
	mmio_write32(state->base+PL031_ICR,PL031_ALARM);
	rtc_alarm_capture(state->dev,event);
	return true;
}

static bool pl031_alarm_irq(unsigned irq,void*arg){
	pl031_state*state=arg;
	rtc_alarm_event event={0};
	bool pending;
	wake_source*wake;
	uint64_t ticket=0;
	(void)irq;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	pending=!!(mmio_read32(state->base+PL031_MIS)&PL031_ALARM);
	wake=state->wake;
	if(pending){
		pl031_alarm_irq_locked(state,true,&event);
		ticket=wake_source_signal_irq(wake);
	}
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(pending)rtc_alarm_notify_wakeup(state->dev,&event,wake,ticket);
	return pending;
}

#ifdef CONFIG_SELFTEST
bool pl031_test_alarm_irq(device*dev){
	pl031_state*state=dev?dev->data:NULL;
	rtc_alarm_event event={0};
	bool fired;
	if(!state||!state->base)return false;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	fired=pl031_alarm_irq_locked(state,true,&event);
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(fired)rtc_alarm_notify(state->dev,&event);
	return fired;
}
#endif

static const rtc_ops pl031_ops={
	.read_time=pl031_read,
	.set_time=pl031_set_time,
	.read_alarm=pl031_read_alarm,
	.set_alarm=pl031_set_alarm,
	.alarm_enable=pl031_alarm_enable,
	.alarm_granularity_sec=1,
	.alarm_range_min_sec=0,
	.alarm_range_max_sec=UINT32_MAX,
};

static int pl031_probe(device*dev){
	int r;
	irq_type type;
	pl031_state*state;
	if(unlikely(!dev||!dev->driver||!(state=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res))RET(ENODEV);
	if(unlikely(dev->res->length<PL031_REGISTER_SIZE))RET(ERANGE);
	state->base=(void*)(uintptr_t)dev->res->base;
	state->dev=dev;
	spinlock_init(&state->lock);
	if((r=of_irq_get(&dev->of,0,&state->irq,&type))!=0)return r;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(state->irq,type))!=0&&r!=ENOTSUP)return r;
	mmio_write32(state->base+PL031_IMSC,0);
	mmio_write32(state->base+PL031_ICR,PL031_ALARM);
	mmio_write32(state->base+PL031_CR,mmio_read32(state->base+PL031_CR)|PL031_ENABLE);
	if((r=irq_register(state->irq,pl031_alarm_irq,state,"pl031-alarm"))!=0)return r;
	state->irq_registered=true;
	r=rtc_register_ops(dev,&pl031_ops);
	if(r&&r!=EEXIST){
		(void)irq_unregister_handler(state->irq,pl031_alarm_irq,state);
		state->irq_registered=false;
		return r;
	}
	state->rtc_registered=!r;
	irq_enable(state->irq);
	wake_source*wake;
	if(state->rtc_registered&&suspend_wake_irq_configured()&&!wake_source_register("rtc",&wake)){
		uintn_t flags=spinlock_lock_irqsave(&state->lock);
		state->wake=wake;
		wake_source_set_irq(wake,true);
		wake_source_arm_irq(wake,!!(mmio_read32(state->base+PL031_IMSC)&PL031_ALARM));
		spinlock_unlock_irqrestore(&state->lock,flags);
	}
	dev_info(
		dev,"ARM PL031 RTC at 0x%"FMT_H64" (0x%"FMT_HN")",
		dev->res->real,(uintn_t)state->base
	);
	RET(0);
}

static int pl031_remove(device*dev){
	pl031_state*state=dev?dev->data:NULL;
	int r;
	if(!state)return 0;
	wake_source_set_irq(state->wake,false);
	(void)pl031_alarm_enable(dev,false);
	if(state->irq_registered){
		irq_disable(state->irq);
		if((r=irq_unregister_handler(state->irq,pl031_alarm_irq,state))!=0&&r!=ENOENT)return r;
		state->irq_registered=false;
	}
	if(state->rtc_registered){
		if((r=rtc_unregister(dev))!=0&&r!=ENOENT)return r;
		state->rtc_registered=false;
	}
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	wake_source*wake=state->wake;
	state->wake=NULL;
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(wake)(void)wake_source_unregister(wake);
	return 0;
}

static of_match pl031_of_match[]={
	{"arm,pl031",NULL},
	{NULL,NULL},
};

static struct driver pl031={
	.id        = "arm-pl031",
	.name      = "ARM PrimeCell PL031 RTC",
	.type      = DRIVER_GENERIC,
	.probe     = pl031_probe,
	.remove    = pl031_remove,
	.data_size = sizeof(pl031_state),
	.of        = pl031_of_match,
	.features  = {
		.mmio = true,
		.translatable = true,
		.irq = true,
	},
};

REGISTER_DRIVER(pl031);

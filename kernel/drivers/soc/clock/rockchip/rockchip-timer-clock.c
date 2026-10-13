/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Rockchip timer clockevent/clocksource support, adapted from Linux.
 */

#define TAG "rk-timer"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/clockevent.h>
#include<kernel/core/irq.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<platform.h>

#define RK_TIMER_LOAD_COUNT0       0x00U
#define RK_TIMER_LOAD_COUNT1       0x04U
#define RK_TIMER_CURRENT_VALUE0    0x08U
#define RK_TIMER_CONTROL_RK3288    0x10U
#define RK_TIMER_INT_STATUS        0x18U
#define RK_TIMER_CONTROL_RK3399    0x1cU

#define RK_TIMER_ENABLE            BIT(0)
#define RK_TIMER_USER_DEFINED      BIT(1)
#define RK_TIMER_INT_UNMASK        BIT(2)

typedef struct rk_timer_variant{
	uint8_t control_offset;
}rk_timer_variant;

typedef struct rk_timer{
	device*dev;
	uint8_t*base;
	uint8_t*control;
	clk*pclock;
	clk*clock;
	uint64_t frequency;
	unsigned irq;
	clockevent_device event;
	clocksource source;
	bool pclock_enabled;
	bool clock_enabled;
}rk_timer;

static unsigned rk_timer_instances;

static inline void rk_timer_write(rk_timer*timer,unsigned reg,uint32_t value){
	mmio_write32(timer->base+reg,value);
}

static inline void rk_timer_disable(rk_timer*timer){
	mmio_write32(timer->control,0);
}

static inline void rk_timer_enable(rk_timer*timer,uint32_t flags){
	mmio_write32(timer->control,RK_TIMER_ENABLE|flags);
}

static inline void rk_timer_clear(rk_timer*timer){
	rk_timer_write(timer,RK_TIMER_INT_STATUS,1);
}

static void rk_timer_load(rk_timer*timer,uint64_t cycles){
	rk_timer_write(timer,RK_TIMER_LOAD_COUNT0,(uint32_t)cycles);
	rk_timer_write(timer,RK_TIMER_LOAD_COUNT1,(uint32_t)(cycles>>32));
}

static int rk_timer_next(uint64_t cycles,clockevent_device*event){
	rk_timer*timer=container_of(event,rk_timer,event);
	if(!cycles)cycles=1;
	if(cycles>UINT32_MAX)cycles=UINT32_MAX;
	rk_timer_disable(timer);
	rk_timer_clear(timer);
	rk_timer_load(timer,cycles);
	rk_timer_enable(timer,RK_TIMER_USER_DEFINED|RK_TIMER_INT_UNMASK);
	return 0;
}

static void rk_timer_shutdown(clockevent_device*event){
	rk_timer*timer=container_of(event,rk_timer,event);
	rk_timer_disable(timer);
	rk_timer_clear(timer);
}

static uint64_t rk_timer_source_read(clocksource*source){
	rk_timer*timer=container_of(source,rk_timer,source);
	return ~(uint64_t)mmio_read32(timer->base+RK_TIMER_CURRENT_VALUE0);
}

static void rk_timer_release(rk_timer*timer){
	if(timer->clock){
		if(timer->clock_enabled)clk_disable_unprepare(timer->clock);
		clk_put(timer->clock);
	}
	if(timer->pclock){
		if(timer->pclock_enabled)clk_disable_unprepare(timer->pclock);
		clk_put(timer->pclock);
	}
	timer->clock=timer->pclock=NULL;
	timer->clock_enabled=timer->pclock_enabled=false;
}

static int rk_timer_register_event(rk_timer*timer){
	int r;
	timer->event=(clockevent_device){
		.name="rk_timer",
		.irq=timer->irq,
		.rating=250,
		.frequency=timer->frequency,
		.tick_cycles=MAX(timer->frequency/100U,1U),
		.min_delta=1,
		.max_delta=UINT32_MAX,
		.set_next_event=rk_timer_next,
		.shutdown=rk_timer_shutdown,
	};
	r=clockevent_register(&timer->event);
	return r==EBUSY?0:r;
}

static int rk_timer_register_source(rk_timer*timer){
	int r;
	rk_timer_disable(timer);
	rk_timer_clear(timer);
	rk_timer_load(timer,UINT32_MAX);
	rk_timer_enable(timer,0);
	timer->source=(clocksource){
		.name="rk_timer",
		.read=rk_timer_source_read,
		.frequency=timer->frequency,
		.rating=250,
		.mask_bits=32,
	};
	r=clocksource_register(&timer->source);
	if(r==EBUSY){
		rk_timer_disable(timer);
		return 0;
	}
	return r;
}

static int rk_timer_probe(device*dev){
	const rk_timer_variant*variant;
	rk_timer*timer;
	irq_type type;
	unsigned instance;
	uint64_t minimum_size;
	int r;
	if(unlikely(!dev))return ENODEV;
	timer=dev->data;
	if(unlikely(!timer||!dev->res||dev->res->next))return ENODEV;
	variant=dev->of.match?dev->of.match->data:NULL;
	if(unlikely(!variant))return ENODEV;
	minimum_size=(uint64_t)MAX(variant->control_offset+4U,RK_TIMER_INT_STATUS+4U);
	if(unlikely(dev->res->length<minimum_size))return ENODEV;
	memzero(timer,sizeof(*timer));
	timer->dev=dev,timer->base=(uint8_t*)(uintptr_t)dev->res->base;
	timer->control=timer->base+variant->control_offset;
	if(!(timer->pclock=clk_get(dev,"pclk")))return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(timer->pclock))!=0)goto fail;
	timer->pclock_enabled=true;
	if(!(timer->clock=clk_get(dev,"timer"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(timer->clock))!=0)goto fail;
	timer->clock_enabled=true;
	if(!(timer->frequency=clk_get_rate(timer->clock))){
		r=EINVAL;
		goto fail;
	}
	if((r=of_irq_get(&dev->of,0,&timer->irq,&type))!=0)goto fail;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(timer->irq,type))!=0&&r!=ENOTSUP)
		goto fail;
	rk_timer_disable(timer);
	rk_timer_clear(timer);
	instance=__atomic_load_n(&rk_timer_instances,__ATOMIC_RELAXED);
	r=instance?rk_timer_register_source(timer):rk_timer_register_event(timer);
	if(r)goto fail;
	__atomic_fetch_add(&rk_timer_instances,1,__ATOMIC_RELAXED);
	dev_info(dev,"Rockchip timer %s at 0x%"FMT_H64" (%"FMT_U64" Hz)",instance?"clocksource":"clockevent",dev->res->real,timer->frequency);
	return 0;
fail:
	rk_timer_release(timer);
	return r;
}

static const rk_timer_variant rk3288_timer={.control_offset=RK_TIMER_CONTROL_RK3288};
static const rk_timer_variant rk3399_timer={.control_offset=RK_TIMER_CONTROL_RK3399};

static of_match rk_timer_matches[]={
	{"rockchip,px30-timer",&rk3288_timer},
	{"rockchip,rk3036-timer",&rk3288_timer},
	{"rockchip,rk3128-timer",&rk3288_timer},
	{"rockchip,rk3188-timer",&rk3288_timer},
	{"rockchip,rk3228-timer",&rk3288_timer},
	{"rockchip,rk3229-timer",&rk3288_timer},
	{"rockchip,rk3288-timer",&rk3288_timer},
	{"rockchip,rk3368-timer",&rk3288_timer},
	{"rockchip,rk3399-timer",&rk3399_timer},
	{"rockchip,rk3576-timer",&rk3288_timer},
	{"rockchip,rk3588-timer",&rk3288_timer},
	{"rockchip,rv1108-timer",&rk3288_timer},
	{"rockchip,rv1126-timer",&rk3288_timer},
	{NULL,NULL},
};

static driver rk_timer_driver={
	.id="rockchip-timer",
	.name="Rockchip timer",
	.type=DRIVER_TIMER,
	.data_size=sizeof(rk_timer),
	.probe=rk_timer_probe,
	.of=rk_timer_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rk_timer_driver);

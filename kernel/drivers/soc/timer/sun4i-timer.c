/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Allwinner A10/A23/V3s/Suniv timer, adapted from Linux timer-sun4i.c.
 */

#define TAG "sun4i-timer"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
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

#define SUN4I_TIMER_IRQ_ENABLE          0x00U
#define SUN4I_TIMER_IRQ_STATUS          0x04U
#define SUN4I_TIMER_CONTROL(_id)        (0x10U+0x10U*(_id))
#define SUN4I_TIMER_INTERVAL(_id)       (0x14U+0x10U*(_id))
#define SUN4I_TIMER_CURRENT(_id)        (0x18U+0x10U*(_id))
#define SUN4I_TIMER_ENABLE              BIT(0)
#define SUN4I_TIMER_RELOAD              BIT(1)
#define SUN4I_TIMER_CLOCK_OSC24M        BIT(2)
#define SUN4I_TIMER_ONESHOT             BIT(7)
#define SUN4I_TIMER_EVENT               0U
#define SUN4I_TIMER_SOURCE              1U
#define SUN4I_TIMER_SYNC_TICKS          3U
#define SUN4I_TIMER_SYNC_LIMIT          1000000U

typedef struct sun4i_timer{
	device*dev;
	uint8_t*base;
	clk*clock;
	uint64_t frequency;
	unsigned irq;
	clocksource source;
	clockevent_device event;
	bool clock_enabled;
}sun4i_timer;

static inline uint32_t sun4i_timer_read(sun4i_timer*timer,unsigned offset){
	return mmio_read32(timer->base+offset);
}

static inline void sun4i_timer_write(sun4i_timer*timer,unsigned offset,uint32_t value){
	mmio_write32(timer->base+offset,value);
}

static int sun4i_timer_sync(sun4i_timer*timer){
	uint32_t old=sun4i_timer_read(timer,SUN4I_TIMER_CURRENT(SUN4I_TIMER_SOURCE));
	for(unsigned spin=0;spin<SUN4I_TIMER_SYNC_LIMIT;spin++)
		if(old-sun4i_timer_read(timer,SUN4I_TIMER_CURRENT(SUN4I_TIMER_SOURCE))>=SUN4I_TIMER_SYNC_TICKS)return 0;
	return ETIMEDOUT;
}

static int sun4i_timer_stop(sun4i_timer*timer,unsigned id){
	uint32_t control=sun4i_timer_read(timer,SUN4I_TIMER_CONTROL(id));
	sun4i_timer_write(timer,SUN4I_TIMER_CONTROL(id),control&~SUN4I_TIMER_ENABLE);
	return sun4i_timer_sync(timer);
}

static void sun4i_timer_clear_event(sun4i_timer*timer){
	sun4i_timer_write(timer,SUN4I_TIMER_IRQ_STATUS,BIT(SUN4I_TIMER_EVENT));
}

static int sun4i_timer_next(uint64_t cycles,clockevent_device*event){
	sun4i_timer*timer=container_of(event,sun4i_timer,event);
	uint32_t value;
	int r;
	if(cycles<=SUN4I_TIMER_SYNC_TICKS)cycles=SUN4I_TIMER_SYNC_TICKS+1U;
	if(cycles>UINT32_MAX)cycles=UINT32_MAX;
	if((r=sun4i_timer_stop(timer,SUN4I_TIMER_EVENT))!=0)return r;
	sun4i_timer_clear_event(timer);
	sun4i_timer_write(timer,SUN4I_TIMER_INTERVAL(SUN4I_TIMER_EVENT),(uint32_t)cycles-SUN4I_TIMER_SYNC_TICKS);
	value=SUN4I_TIMER_CLOCK_OSC24M|SUN4I_TIMER_ONESHOT|SUN4I_TIMER_RELOAD|SUN4I_TIMER_ENABLE;
	sun4i_timer_write(timer,SUN4I_TIMER_CONTROL(SUN4I_TIMER_EVENT),value);
	return 0;
}

static void sun4i_timer_shutdown(clockevent_device*event){
	sun4i_timer*timer=container_of(event,sun4i_timer,event);
	(void)sun4i_timer_stop(timer,SUN4I_TIMER_EVENT);
	sun4i_timer_clear_event(timer);
}

static uint64_t sun4i_timer_source_read(clocksource*source){
	sun4i_timer*timer=container_of(source,sun4i_timer,source);
	return ~(uint64_t)sun4i_timer_read(timer,SUN4I_TIMER_CURRENT(SUN4I_TIMER_SOURCE));
}

static void sun4i_timer_release(sun4i_timer*timer){
	if(!timer)return;
	sun4i_timer_write(timer,SUN4I_TIMER_IRQ_ENABLE,0);
	sun4i_timer_write(timer,SUN4I_TIMER_CONTROL(SUN4I_TIMER_EVENT),0);
	sun4i_timer_write(timer,SUN4I_TIMER_CONTROL(SUN4I_TIMER_SOURCE),0);
	if(timer->clock){
		if(timer->clock_enabled)clk_disable_unprepare(timer->clock);
		clk_put(timer->clock);
	}
	timer->clock=NULL;
	timer->clock_enabled=false;
}

static int sun4i_timer_probe(device*dev){
	sun4i_timer*timer;
	irq_type type;
	uint32_t irq_enable;
	bool source_busy=false;
	bool event_busy=false;
	int r;
	if(unlikely(!dev||!(timer=dev->data)||!dev->res||dev->res->next||dev->res->length<SUN4I_TIMER_CURRENT(SUN4I_TIMER_SOURCE)+4U))return ENODEV;
	memzero(timer,sizeof(*timer));
	timer->dev=dev;
	timer->base=(uint8_t*)(uintptr_t)dev->res->base;
	if(!(timer->clock=clk_get(dev,NULL)))return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(timer->clock))!=0)goto fail;
	timer->clock_enabled=true;
	if(!(timer->frequency=clk_get_rate(timer->clock))){
		r=EINVAL;
		goto fail;
	}
	if((r=of_irq_get(&dev->of,0,&timer->irq,&type))!=0)goto fail;
	if(timer->irq>=IRQ_COUNT){
		r=EINVAL;
		goto fail;
	}
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(timer->irq,type))!=0&&r!=ENOTSUP)goto fail;
	sun4i_timer_write(timer,SUN4I_TIMER_INTERVAL(SUN4I_TIMER_SOURCE),UINT32_MAX);
	sun4i_timer_write(
		timer,SUN4I_TIMER_CONTROL(SUN4I_TIMER_SOURCE),SUN4I_TIMER_CLOCK_OSC24M|SUN4I_TIMER_RELOAD|SUN4I_TIMER_ENABLE
	);
	timer->source=(clocksource){
		.name="sun4i_timer",
		.read=sun4i_timer_source_read,
		.frequency=timer->frequency,
		.rating=350,
		.mask_bits=32,
	};
	if((r=clocksource_register(&timer->source))==EBUSY)source_busy=true;
	else if(r)goto fail;
	sun4i_timer_write(timer,SUN4I_TIMER_CONTROL(SUN4I_TIMER_EVENT),SUN4I_TIMER_CLOCK_OSC24M);
	if((r=sun4i_timer_stop(timer,SUN4I_TIMER_EVENT))!=0)goto fail;
	sun4i_timer_clear_event(timer);
	timer->event=(clockevent_device){
		.name="sun4i_tick",
		.irq=timer->irq,
		.rating=350,
		.frequency=timer->frequency,
		.tick_cycles=MAX(timer->frequency/100U,1U),
		.min_delta=SUN4I_TIMER_SYNC_TICKS+1U,
		.max_delta=UINT32_MAX,
		.set_next_event=sun4i_timer_next,
		.shutdown=sun4i_timer_shutdown,
	};
	if((r=clockevent_register(&timer->event))==EBUSY)event_busy=true;
	else if(r)goto fail;
	if(!event_busy){
		irq_enable=sun4i_timer_read(timer,SUN4I_TIMER_IRQ_ENABLE)|BIT(SUN4I_TIMER_EVENT);
		sun4i_timer_write(timer,SUN4I_TIMER_IRQ_ENABLE,irq_enable);
	}
	if(source_busy&&event_busy)sun4i_timer_release(timer);
	dev_info(dev,"Allwinner timer at 0x%"FMT_H64" (%"FMT_U64" Hz)",dev->res->real,timer->frequency);
	return 0;
fail:
	if(!timer->source.registered&&!timer->event.registered)sun4i_timer_release(timer);
	return r;
}

static of_match sun4i_timer_matches[]={
	{"allwinner,sun4i-a10-timer",NULL},
	{"allwinner,sun8i-a23-timer",NULL},
	{"allwinner,sun8i-v3s-timer",NULL},
	{"allwinner,suniv-f1c100s-timer",NULL},
	{NULL,NULL},
};

static driver sun4i_timer_driver={
	.id="sun4i-timer",
	.name="Allwinner A10/A23/V3s/Suniv timer",
	.type=DRIVER_TIMER,
	.data_size=sizeof(sun4i_timer),
	.probe=sun4i_timer_probe,
	.of=sun4i_timer_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sun4i_timer_driver);

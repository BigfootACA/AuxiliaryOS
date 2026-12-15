/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM architected generic timer clocksource and clockevent driver
 *
 */

#define TAG "arch_timer"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<string.h>
#include<libfdt.h>
#include<readable.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/clockevent.h>

#define TIMER_HZ 100
#define ARM_TIMER_VIRT_INDEX 2

static clocksource arm_clocksource;

static uint64_t arm_clocksource_read(clocksource*source){
	(void)source;
	return arm_read_cntpct();
}

static int arm_timer_dt_node(void){
	int node=-1;
	if(unlikely(!fdt_address))return -FDT_ERR_NOTFOUND;
	while((node=fdt_node_offset_by_compatible(fdt_address,node,"arm,armv8-timer"))>=0)
		if(fdt_is_enabled(fdt_address,node))return node;
	node=-1;
	while((node=fdt_node_offset_by_compatible(fdt_address,node,"arm,armv7-timer"))>=0)
		if(fdt_is_enabled(fdt_address,node))return node;
	return -FDT_ERR_NOTFOUND;
}

static uint64_t arm_timer_dt_frequency(int node){
	uint32_t frequency=0;
	if(unlikely(!fdt_address||node<0))return 0;
	if(fdt_getprop_u32(fdt_address,node,"clock-frequency",0,&frequency)!=0)
		return 0;
	return frequency;
}

void arm_timer_init(void){
	char buff[64];
	uint64_t frequency;
	int node;
	int r;
	if(clocksource_is_initialized())return;
	/* ARM926 and other pre-generic-timer CPUs must not execute CNTFRQ. */
	if((node=arm_timer_dt_node())<0)return;
	frequency=arm_read_cntfrq();
	if(!frequency)frequency=arm_timer_dt_frequency(node);
	if(unlikely(!frequency)){
		log_warn("CNTFRQ is zero, generic timer is unavailable");
		return;
	}
	arm_clocksource=(clocksource){
		.name="arch_sys_counter",
		.read=arm_clocksource_read,
		.frequency=frequency,
		.rating=400,
		.mask_bits=64,
		.raw_counter=true,
	};
	r=clocksource_register(&arm_clocksource);
	if(unlikely(r!=0)){
		log_warn("register generic timer clocksource failed: %s",strerror(r));
		return;
	}
	log_info("arm timer frequency: %s",readable_float_hz(buff,frequency));
}

static int arm_timer_set_next_event(uint64_t cycles,clockevent_device*event){
	(void)event;
	if(!cycles)cycles=1;
	arm_write_cntv_tval((uint32_t)MIN(cycles,(uint64_t)INT32_MAX));
	arm_write_cntv_ctl(1);
	return 0;
}

static void arm_timer_shutdown(clockevent_device*event){
	(void)event;
	arm_write_cntv_ctl(0);
}

struct arm_arch_timer_data{
	clockevent_device event;
};

static int arm_timer_probe(device*dev){
	struct arm_arch_timer_data*data;
	unsigned irq=IRQ_SPURIOUS;
	irq_type type=IRQ_TYPE_NONE;
	uint32_t dt_frequency=0;
	int r;
	if(unlikely(!dev||!(data=dev->data)))RET(EINVAL);
	if(unlikely(!clocksource_is_initialized()))RET(EPROBE_DEFER);
	/* The standard ARM timer binding orders the virtual PPI third. */
	if(dev->acpi){
		const struct acpi_timer_info*info=NULL;
		if((r=acpi_timer_firmware(&info))!=0)RET(r);
		irq=info->gsiv[2];
		if(!irq||irq>=IRQ_SPURIOUS)RET(EINVAL);
		type=info->flags[2]&1?IRQ_TYPE_EDGE_RISING:IRQ_TYPE_LEVEL_HIGH;
		if(info->flags[2]&2)
			type=info->flags[2]&1?IRQ_TYPE_EDGE_FALLING:IRQ_TYPE_LEVEL_LOW;
	}else r=of_irq_get(&dev->of,ARM_TIMER_VIRT_INDEX,&irq,&type);
	if(unlikely(r!=0))RET(r);
	if(type!=IRQ_TYPE_NONE){
		r=irq_set_type(irq,type);
		/* Some GICs leave PPI polarity fixed by firmware. */
		if(r&&r!=ENOTSUP)RET(r);
	}
	if(!dev->acpi&&of_read_u32(&dev->of,"clock-frequency",&dt_frequency)==0&&dt_frequency)
		clocksource_set_frequency(&arm_clocksource,dt_frequency);
	data->event=(clockevent_device){
		.name="arch_sys_timer",
		.irq=irq,
		.rating=450,
		.frequency=clocksource_frequency(),
		.tick_cycles=MAX(clocksource_frequency()/TIMER_HZ,1),
		.min_delta=1,
		.max_delta=INT32_MAX,
		.set_next_event=arm_timer_set_next_event,
		.shutdown=arm_timer_shutdown,
		.per_cpu=true,
	};
	return clockevent_register(&data->event);
}

static const char*arm_timer_desc="ARM Generic Timer";

static of_match arm_arch_timer_of_match[]={
	{"arm,armv8-timer",&arm_timer_desc},
	{"arm,armv7-timer",&arm_timer_desc},
	{NULL,NULL},
};

extern const struct driver_acpi_ops arm_timer_acpi;

static driver arm_arch_timer_driver={
	.acpi=&arm_timer_acpi,
	.id="arm-arch-timer",
	.name="ARM Architected Generic Timer",
	.type=DRIVER_TIMER,
	.data_size=sizeof(struct arm_arch_timer_data),
	.probe=arm_timer_probe,
	.of=arm_arch_timer_of_match,
	.features={.irq=true},
};

REGISTER_DRIVER(arm_arch_timer_driver);

void arch_timer_irq_init(void){
	clockevent_device*event=clockevent_get_current();
	if(unlikely(!event||!irq_is_ready()))return;
	if(unlikely(!event->started)){
		if(clockevent_start(event)!=0)return;
		log_info("scheduling tick at %d Hz (%"FMT_U32" ticks)",TIMER_HZ,(uint32_t)event->tick_cycles);
		return;
	}
	clockevent_start_current_cpu();
}

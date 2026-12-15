/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv8 Generic Timer clocksource and clockevent driver
 *
 */

#define TAG "arch_timer"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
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
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/clockevent.h>
#include<kernel/core/boot-info.h>
#include<kernel/firmware/acpi-input.h>
#include<arch/arm64/hyp-timer.h>

#define TIMER_HZ 100
#define ARM_TIMER_VIRT_INDEX 2

typedef enum arm_timer_irq_index{
	ARM_TIMER_IRQ_SECURE_PHYSICAL,
	ARM_TIMER_IRQ_PHYSICAL,
	ARM_TIMER_IRQ_VIRTUAL,
	ARM_TIMER_IRQ_HYPERVISOR_PHYSICAL,
	ARM_TIMER_IRQ_HYPERVISOR_VIRTUAL,
}arm_timer_irq_index;

static clocksource arm_clocksource;
static bool host_physical_timer;

static int arm64_acpi_timer_irq_from_info(const struct acpi_timer_info*info,
	arm_timer_irq_index index,unsigned*irq,irq_type*type){
	if(!info)return ENODEV;
	if(index>ARM_TIMER_IRQ_HYPERVISOR_VIRTUAL||!info->gsiv[index])return ENOENT;
	*irq=info->gsiv[index];
	*type=info->flags[index]&1?IRQ_TYPE_EDGE_RISING:IRQ_TYPE_LEVEL_HIGH;
	if(info->flags[index]&2)
		*type=info->flags[index]&1?IRQ_TYPE_EDGE_FALLING:IRQ_TYPE_LEVEL_LOW;
	return 0;
}

static int arm64_acpi_timer_irq(arm_timer_irq_index index,unsigned*irq,irq_type*type){
	const struct acpi_timer_info*info=NULL;
	if(acpi_timer_firmware(&info)!=0||!info)return ENODEV;
	return arm64_acpi_timer_irq_from_info(info,index,irq,type);
}

static int arm64_acpi_host_timer_irq(bool vhe,unsigned*irq,irq_type*type,
	bool*physical){
	const struct acpi_timer_info*info=NULL;
	int r;
	if(physical)*physical=false;
	if(acpi_timer_firmware(&info)!=0||!info)return ENODEV;
	if(!vhe)return arm64_acpi_timer_irq_from_info(info,ARM_TIMER_IRQ_VIRTUAL,irq,type);
	r=arm64_acpi_timer_irq_from_info(info,ARM_TIMER_IRQ_HYPERVISOR_VIRTUAL,irq,type);
	if(!r)return 0;
	r=arm64_acpi_timer_irq_from_info(info,ARM_TIMER_IRQ_HYPERVISOR_PHYSICAL,irq,type);
	if(!r&&physical)*physical=true;
	return r;
}

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
int arm64_arch_timer_select_acpi_test(bool vhe,const struct acpi_timer_info*info,
	unsigned*irq,bool*physical){
	irq_type type=IRQ_TYPE_NONE;
	int r;
	if(!info||!irq||!physical)return EINVAL;
	*physical=false;
	if(!vhe)return arm64_acpi_timer_irq_from_info(info,ARM_TIMER_IRQ_VIRTUAL,irq,&type);
	r=arm64_acpi_timer_irq_from_info(info,ARM_TIMER_IRQ_HYPERVISOR_VIRTUAL,irq,&type);
	if(!r)return 0;
	r=arm64_acpi_timer_irq_from_info(info,ARM_TIMER_IRQ_HYPERVISOR_PHYSICAL,irq,&type);
	if(!r)*physical=true;
	return r;
}
#endif

static int arm64_timer_get_irq(arm_timer_irq_index index,unsigned*irq,irq_type*type){
	if(!irq||!type)return EINVAL;
	if(!irq_is_ready())return EPROBE_DEFER;
	if(boot_info.source==BOOT_SOURCE_ACPI)return arm64_acpi_timer_irq(index,irq,type);
	if(!fdt_address)return ENODEV;
	int node=fdt_node_offset_by_compatible(fdt_address,-1,"arm,armv8-timer");
	if(node<0)node=fdt_node_offset_by_compatible(fdt_address,-1,"arm,armv7-timer");
	if(node<0||!fdt_is_enabled(fdt_address,node))return ENODEV;
	of_node timer={.fdt=&fdt_address,.node=node};
	return of_irq_get(&timer,index,irq,type);
}

int arm64_hyp_timer_get_irq(unsigned*irq,irq_type*type){
	return arm64_timer_get_irq(ARM_TIMER_IRQ_HYPERVISOR_PHYSICAL,irq,type);
}

int arm64_virtual_timer_get_irq(unsigned*irq,irq_type*type){
	return arm64_timer_get_irq(ARM_TIMER_IRQ_VIRTUAL,irq,type);
}

static uint64_t arm_clocksource_read(clocksource*source){
	(void)source;
	return arm_read_cntpct();
}

static uint64_t arm_timer_dt_frequency(void){
	int node;
	uint32_t frequency=0;
	if(unlikely(!fdt_address))return 0;
	node=fdt_node_offset_by_compatible(fdt_address,-1,"arm,armv8-timer");
	if(node<0)node=fdt_node_offset_by_compatible(
		fdt_address,-1,"arm,armv7-timer"
	);
	if(node<0||!fdt_is_enabled(fdt_address,node))return 0;
	if(fdt_getprop_u32(fdt_address,node,"clock-frequency",0,&frequency)!=0)
		return 0;
	return frequency;
}

void arm_timer_init(void){
	char buff[64];
	uint64_t frequency;
	int r;
	if(clocksource_is_initialized())return;
	frequency=arm_read_cntfrq();
	if(!frequency)frequency=arm_timer_dt_frequency();
	PANIC_IF(
		boot_info.source==BOOT_SOURCE_ACPI&&!frequency,
		"ACPI generic timer has no CNTFRQ frequency"
	);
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
	log_info("arm64 timer frequency: %s",readable_float_hz(buff,frequency));
}

static int arm_timer_set_next_event(uint64_t cycles,clockevent_device*event){
	(void)event;
	if(!cycles)cycles=1;
	if(host_physical_timer){
		arm_write_cntp_tval((uintn_t)MIN(cycles,(uint64_t)INT32_MAX));
		arm_write_cntp_ctl(1);
	}else{
		arm_write_cntv_tval((uintn_t)MIN(cycles,(uint64_t)INT32_MAX));
		arm_write_cntv_ctl(1);
	}
	return 0;
}

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
int arm_arch_timer_test_program(uint64_t cycles,uint64_t*before,uint64_t*programmed,uint64_t*after){
	clockevent_device*event=clockevent_get_current();
	if(!event||event->set_next_event!=arm_timer_set_next_event)return ENOTSUP;
	uintn_t flags=irq_save();
	uint64_t ctl=host_physical_timer?arm_read_cntp_ctl():arm_read_cntv_ctl();
	uint64_t saved=host_physical_timer?arm_read_cntp_cval():arm_read_cntv_cval();
	*before=host_physical_timer?arm_read_cntpct():arm_read_cntvct();
	int result=arm_timer_set_next_event(cycles,event);
	*programmed=host_physical_timer?arm_read_cntp_cval():arm_read_cntv_cval();
	*after=host_physical_timer?arm_read_cntpct():arm_read_cntvct();
	if(host_physical_timer){
		arm_write_cntp_cval(saved);
		arm_write_cntp_ctl(ctl);
	}else{
		arm_write_cntv_cval(saved);
		arm_write_cntv_ctl(ctl);
	}
	irq_restore(flags);
	return result;
}
#endif

static void arm_timer_shutdown(clockevent_device*event){
	(void)event;
	if(host_physical_timer)arm_write_cntp_ctl(0);
	else arm_write_cntv_ctl(0);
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
	host_physical_timer=false;
	/* The standard firmware order puts the virtual PPI in slot three. */
	if(dev->acpi){
		r=arm64_acpi_host_timer_irq(arm64_host_is_vhe(),&irq,&type,
		&host_physical_timer);
	}else{
		r=of_irq_get(&dev->of,ARM_TIMER_VIRT_INDEX,&irq,&type);
		if(arm64_host_is_vhe()){
			r=of_irq_get(&dev->of,ARM_TIMER_IRQ_HYPERVISOR_VIRTUAL,&irq,&type);
			if(r){
				r=of_irq_get(&dev->of,ARM_TIMER_IRQ_HYPERVISOR_PHYSICAL,&irq,&type);
				if(!r)host_physical_timer=true;
			}
		}
	}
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

#endif
static of_match arm_arch_timer_of_match[]={
	OF_MATCH("arm,armv8-timer",&arm_timer_desc),
	OF_MATCH("arm,armv7-timer",&arm_timer_desc),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(arm_timer_acpi,arm_arch_timer_of_match,false);
#else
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
		log_debug("scheduling tick at %d Hz (%"FMT_U64" ticks)",TIMER_HZ,event->tick_cycles);
		return;
	}
	clockevent_start_current_cpu();
}
#endif

/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7 platform setup
 */

#define TAG "cpu"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<implement.h>
#include<platform.h>
#include<context.h>
#include<kernel/log.h>
#include<kernel/context.h>
#include<kernel/kernel.h>
#include<kernel/driver.h>
#include<kernel/irq.h>
#include<kernel/timer.h>

#define ARM_MODE_SVC U(0x13)

cpu_architecture cpu_arch=ARCH_ARM;
extern volatile uintn_t boot_status;
extern void arm_timer_init(void);

void arch_early_setup(void){
	uintn_t cpsr=arm_read_daif();
	uintn_t mode=cpsr&ARM_CPSR_MODE_MASK;
	libc_implement_init_fallback();
	PANIC_IF(mode!=ARM_MODE_SVC,"ARM kernel entered in mode 0x%02"FMT_HN,mode);
	PANIC_IF((cpsr&ARM_CPSR_T)!=0,"ARM kernel entered in Thumb state");
	log_info("CPU running in ARMv7 SVC mode");
	arm_timer_init();
}

void arch_cpu_setup(void){
	device*dev;
	if(likely((dev=device_find_by_type(DRIVER_INTC)))){
		if(dev->status!=DEVICE_STARTED)driver_call_probe(dev);
	}else log_warn(
		"no interrupt controller found, "
		"scheduling stays cooperative"
	);
	arch_timer_irq_init();
	if(irq_is_ready())arm_enable_irq();
}

void arch_set_boot_status(uintn_t status){
	mem_barrier();
	boot_status=status;
	arm_clean_data_cache_by_mva((uintn_t)&boot_status);
	arm_data_sync_barrier();
}

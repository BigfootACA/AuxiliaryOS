/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 CPU Setup
 *
 */

#define TAG "cpu"
#include<asm.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<platform.h>
#include<cpu-identity.h>
#include<mmu.h>
#include<kernel/core/log.h>
#include<kernel/task/context.h>
#include<kernel/core/kernel.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/time/timer.h>
#include<reference/current_el.h>
#include"../../../drivers/soc/intc/gic-v3.h"

cpu_architecture cpu_arch=ARCH_ARM64;
extern void libc_implement_init_aarch64(void);
extern void arm_timer_init(void);
extern volatile uintn_t boot_status;

void arch_early_setup(void){
	current_el_data real=cpu_real_el;
	current_el_data cur=arm_read_current_el();
	current_el_val rel=real.EL,cel=cur.EL;
	log_info("CPU running in EL%u",rel);
	PANIC_IF(rel==CURR_EL0,"Impossible run under EL0");
	PANIC_IF(rel==CURR_EL3,"Unknown Exception Level");
	PANIC_IF(rel<CURR_EL0||rel>CURR_EL3,"Unknown Exception Level");
	PANIC_IF(cel!=CURR_EL1&&!arm64_host_is_vhe(),"Unsupported host exception level");
	if(arm64_host_is_vhe())log_info("VHE host uses EL2 with E2H/TGE");
	libc_implement_init_aarch64();
	arm_timer_init();
	gic_v3_preserve_boot_tables();
}

void arch_cpu_setup(void){
	/* Its memory is cacheable now, so the boot CPU's cache geometry can be kept. */
	arm_cache_type_note();
	arm_hwcap_note();
	arm_cpu_identity_note();
	arm64_mmu_note_cpu();
	/*
	 * The interrupt controller has to be running before the secondaries
	 * are started. Its cpu interface is per cpu state, and by the time the
	 * normal probe pass runs they are already parked in the idle loop with
	 * nothing left to initialise theirs, so they would idle forever with
	 * their interface switched off.
	 */
	device_probe_type(DRIVER_INTC);
	/* The timer consumes the controller's PPI domain. */
	device_probe_type(DRIVER_TIMER);
	arch_timer_irq_init();
}

void arch_set_boot_status(uintn_t status){
	mem_barrier();
	boot_status=status;
	/* Read once memory is no longer cached. Not discarded: its line has other variables too. */
	arm_clean_data_cache_by_mva((uintn_t)&boot_status);
	mem_barrier();
}

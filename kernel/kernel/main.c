/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel entrypoint
 *
 */

#include<asm.h>
#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<limits.h>
#include<kernel/log.h>
#include<kernel/boot.h>
#include<kernel/driver.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/initdata.h>
#include<kernel/cmdline.h>
#include<kernel/efi-rt.h>
#include<kernel/spinlock.h>
#include<kernel/filesystem.h>
#include<kernel/feature.h>
#include<kernel/task.h>
#include<kernel/driver/cpu.h>
#include<kernel/driver/display.h>
#include<config.h>
#include<platform.h>

volatile int kernel_running=false;

void kernel_runner(cpu*c){
	runnable_t*todo;
	log_info("switching CPU %"FMT_UN" to scheduler",c->index);
	while(kernel_running){
		cpu_wait();
		if(!c->todo)continue;
		todo=c->todo,c->todo=NULL;
		todo(c);
	}
	cpu_freeze();
}

cdecl_attr_used
void kernel_main(void){
	spinlock_set_enabled(true);
	kernel_running=true;

	// init kernel heap for malloc/free
	mm_heap_init();

	// create boot cpu
	cpus_init_boot();

	// print version
	log_info(
		"Kernel version %s (%s) %s",
		CONFIG_VERSION,
		CONFIG_BUILD_FQDN,
		CONFIG_BUILD_DATE
	);

	// validate device tree
	kernel_check_fdt();

	// early cmdline
	cmdline_call_setup(INITDATA_EARLY_CMDLINE);

	// init system root device
	PANIC_IF(
		(!device_init_model()||!drv_system),
		"Initialize root device failed: %s",strerr
	);

	// init boot serial devices and flush log buffer
	boot_serial_init();

	// probe uefi runtime
	efi_runtime_init();

	// initialize early consoles
	console_populate();

	// call cmdline parameters setup
	if(cmdline_get_length()>0)
		log_info("Command line: %s",cmdline_get());

	cmdline_call_setup(INITDATA_CMDLINE);

	// probe cpu features
	cpu_feature_init();

	// early setup
	arch_early_setup();

	// init system memory and mmu
	mm_init();

	// probe all secondary cpu
	cpus_probe_fdt();

	// create all devices
	driver_scan_all();

	// init platform mmu
	mm_mmu_init();

	// setup cpu
	arch_cpu_setup();

	// start all secondary cpu
	cpus_start_all();

	// call all kernel constructor
	initdata_run_constructor();

	// probe all devices
	device_probe_all();

	// initialize consoles
	console_populate();

	// initialize filesystem
	filesystem_init();

	extern void cpp_entry();
	cpp_entry();

	// run tasks
	kernel_runner(cpu_get_current());
}

void secondary_main(cpu*c){

	// initialize secondary cpu
	cpus_init_secondary(c);

	// run tasks
	kernel_runner(c);
}

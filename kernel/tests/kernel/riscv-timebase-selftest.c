/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "riscv-timebase-test"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/timer.h>

static int run(void){
	uint32_t frequency=0;
	int cpus=fdt_address?fdt_path_offset(fdt_address,"/cpus"):-1;
	if(cpus<0||fdt_getprop_u32(fdt_address,cpus,"timebase-frequency",0,&frequency)||
		!frequency||clocksource_frequency()!=frequency){
		log_error("FAIL: clocksource frequency differs from the device tree");
		return EIO;
	}
	uint64_t before=timer_read_milliseconds();
	task_msleep(20);
	if(timer_read_milliseconds()<before+20){
		log_error("FAIL: timed sleep returned before its deadline");
		return EIO;
	}
	log_debug("PASS: device-tree timebase %u Hz and timed sleep",frequency);
	return 0;
}

REGISTER_DRIVER_SELFTEST(riscv_timebase,"riscv-timebase",
	"RISC-V timebase self test",run,SELFTEST_DEFAULT);

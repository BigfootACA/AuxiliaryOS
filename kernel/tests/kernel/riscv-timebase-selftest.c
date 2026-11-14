/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "riscv-timebase-test"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/timer.h>
#include<call.h>

static unsigned int failures;
static void check(bool ok,const char*what){
	if(ok)log_info("PASS: %s",what);
	else failures++,log_error("FAIL: %s",what);
}

extern void riscv_timer_test_set_reader(uint32_t (*reader)(bool high));
extern uint64_t riscv_timer_test_read_time(void);
extern riscv_sbi_call riscv_timer_test_set_call(uint64_t deadline);

#if defined(__riscv_xlen) && __riscv_xlen == 32
static const uint32_t test_words[]={
	1,UINT32_MAX,2,
	2,0,2,
};
static size_t test_word_index;
static uint32_t test_reader(bool high){
	uint32_t value=test_words[test_word_index++];
	(void)high;
	return value;
}
#endif

static int run(void){
	uint32_t frequency=0;
	int cpus=fdt_address?of_path_offset(fdt_address,"/cpus"):-1;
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
	{
		riscv_sbi_call call=riscv_timer_test_set_call(
			UINT64_C(0x1234567887654321));
#if defined(__riscv_xlen) && __riscv_xlen == 32
		test_word_index=0;
		riscv_timer_test_set_reader(test_reader);
		check(riscv_timer_test_read_time()==UINT64_C(0x0000000200000000),
			"sample RV32 time across a high-word rollover");
		riscv_timer_test_set_reader(NULL);
		check(call.a0==UINT32_C(0x87654321)&&
			call.a1==UINT32_C(0x12345678),
			"split an RV32 SBI deadline into both words");
#else
		check(call.a0==UINT64_C(0x1234567887654321)&&!call.a1,
			"keep the RV64 SBI deadline in a0");
#endif
	}
	if(failures)return EIO;
	log_debug("PASS: device-tree timebase %u Hz and timed sleep",frequency);
	return 0;
}

REGISTER_DRIVER_SELFTEST(riscv_timebase,"riscv-timebase",
	"RISC-V timebase self test",run,SELFTEST_DEFAULT);

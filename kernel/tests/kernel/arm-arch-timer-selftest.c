/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<platform.h>

#if defined(__aarch64__)
extern int arm_arch_timer_test_program(uint64_t,uint64_t*,uint64_t*,uint64_t*);

static int arm_arch_timer_selftest(void){
	const uint64_t deltas[]={0,1,INT32_MAX,(uint64_t)INT32_MAX+1,UINT32_MAX,UINT64_MAX};
	unsigned passed=0,failed=0;
	for(unsigned i=0;i<ARRAY_SIZE(deltas);i++){
		uint64_t before,programmed,after;
		int result=arm_arch_timer_test_program(deltas[i],&before,&programmed,&after);
		if(result==ENOTSUP)return result;
		uint64_t expected=MAX(MIN(deltas[i],(uint64_t)INT32_MAX),1);
		if(!result&&programmed>=before+expected&&programmed<=after+expected)passed++;
		else failed++,log_error("FAIL: ARM timer delta %llu programs a positive bounded interval",(unsigned long long)deltas[i]);
	}
	log_info("ARM timer delta self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm_arch_timer,"arm-arch-timer","ARM timer signed TVAL deltas",arm_arch_timer_selftest,SELFTEST_ALLOW_ENOTSUP);
#endif

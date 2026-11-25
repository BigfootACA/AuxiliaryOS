/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/task/signal.h>
#include<kernel/tests/selftest.h>
#include<context.h>

#if defined(__x86_64__)&&CONFIG_FULL_SELFTEST
extern void x86_user_trap_signal_test(uint64_t,int*,int*,uint64_t*);
extern uint8_t x86_int3_gate_flags_test(void);

static bool check(bool good,const char*message){
	if(!good)log_error("FAIL: %s",message);
	return good;
}

static int x86_trap_selftest(void){
	unsigned passed=0,failed=0;
	int sig,code;
	uint64_t address;
	x86_user_trap_signal_test(3,&sig,&code,&address);
	(check(x86_int3_gate_flags_test()==0xee,"INT3 IDT gate is callable from user mode")?passed++:failed++);
	(check(sig==SIGTRAP&&code==SI_KERNEL&&address==0,
		"user INT3 reports SIGTRAP with SI_KERNEL and no address")?passed++:failed++);
	log_info("x86 INT3 signal self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(x86_trap,"x86-int3-signal",
	"user INT3 gate and signal mapping",x86_trap_selftest,0);
#endif

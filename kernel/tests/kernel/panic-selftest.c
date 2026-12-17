/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/core/reboot.h>
#include<kernel/tests/selftest.h>
#include"../../kernel/panic-private.h"
#ifdef __aarch64__
#include<psci-reset.h>
#endif

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

#ifdef __aarch64__
/* QEMU can inject a root PSCI node into a supplied DTB. Use a private tree. */
static void check_psci_method(void){
	uint64_t tree[128]={0};
	int bus,node,error;
	const char*method;
	check(!panic_psci_method(NULL),"ignore a missing device tree");
	check(!panic_psci_method(tree),"ignore an invalid FDT header");
	error=fdt_create_empty_tree(tree,sizeof(tree));
	if(!check(!error,"create PSCI fixture"))return;
	bus=fdt_add_subnode(tree,0,"soc");
	if(!check(bus>=0,"create PSCI parent bus"))return;
	node=fdt_add_subnode(tree,bus,"psci");
	if(!check(node>=0,"create nested PSCI node"))return;
	error=fdt_setprop_string(tree,node,"compatible","arm,psci-1.0");
	if(!check(!error,"set nested PSCI binding"))return;
	error=fdt_setprop_string(tree,node,"method","smc");
	if(!check(!error,"set SMC conduit"))return;
	method=panic_psci_method(tree);
	check(method&&!strcmp(method,"smc"),"find /soc/psci");
	error=fdt_setprop_string(tree,node,"method","bad");
	if(!check(!error,"set invalid method"))return;
	check(!panic_psci_method(tree),"reject unknown PSCI method");
	error=fdt_setprop_string(tree,node,"method","hvc");
	if(!check(!error,"set HVC conduit"))return;
	error=fdt_setprop_string(tree,node,"compatible","arm,psci-0.1");
	if(!check(!error,"set legacy PSCI binding"))return;
	check(!panic_psci_method(tree),"PSCI 0.1 has no standard SYSTEM_RESET");
	error=fdt_setprop_string(tree,node,"compatible","arm,psci-0.2");
	if(!check(!error,"set PSCI 0.2 binding"))return;
	method=panic_psci_method(tree);
	check(method&&!strcmp(method,"hvc"),"find HVC reset conduit");

	/* libfdt inserts the new root child before the existing bus. */
	node=fdt_add_subnode(tree,0,"psci");
	if(!check(node>=0,"create root PSCI node"))return;
	error=fdt_setprop_string(tree,node,"compatible","arm,psci-0.2");
	if(!check(!error,"set root PSCI binding"))return;
	error=fdt_setprop_string(tree,node,"method","smc");
	if(!check(!error,"set root SMC conduit"))return;
	method=panic_psci_method(tree);
	check(method&&!strcmp(method,"smc"),"find /psci first");
	error=fdt_setprop_string(tree,node,"status","disabled");
	if(!check(!error,"disable first PSCI node"))return;
	method=panic_psci_method(tree);
	check(method&&!strcmp(method,"hvc"),"skip disabled node and find enabled sibling bus");
}
#endif

static uint64_t fake_counter;

static uint64_t fake_counter_read(void){
	return fake_counter++;
}

static int panic_selftest(void){
	passed=failed=0;
	check(!kernel_panic_reboot_requested(0),"panic=0 keeps the cpu frozen");
	check(
		kernel_panic_reboot_requested(-1)&&!kernel_panic_delay_requested(-1),
		"panic=-1 reboots without waiting"
	);
	check(
		kernel_panic_reboot_requested(10)&&kernel_panic_delay_requested(10),
		"panic=10 reboots after its delay"
	);
	check(kernel_panic_reboot_reset_needed(EBUSY),
		"a panic during reboot requests the architecture reset");
	check(!kernel_panic_reboot_reset_needed(EIO),
		"a failed reboot attempt keeps the diagnostic freeze path");
	check(
		kernel_panic_wait_cycles(10,1000)==10000,
		"panic seconds convert to counter cycles"
	);
	check(kernel_panic_wait_cycles(1,0)==0,"an absent counter has no wait");
	check(
		kernel_panic_wait_cycles(2,UINT64_MAX/2+1)==UINT64_MAX,
		"panic wait saturates instead of overflowing"
	);
	check(
		!kernel_panic_wait_counter(NULL,1000,10),
		"a missing counter read is rejected"
	);
	check(
		!kernel_panic_wait_counter(fake_counter_read,0,10),
		"a zero frequency is rejected"
	);
	check(
		!kernel_panic_wait_counter(fake_counter_read,1000,0),
		"a zero wait is rejected"
	);
	fake_counter=0;
	check(
		kernel_panic_wait_counter(fake_counter_read,1000,100)&&fake_counter>=101,
		"the panic wait runs without a clocksource"
	);
#ifdef __aarch64__
	uint64_t frequency=0,cycles;
	check_psci_method();
	check(
		arch_panic_counter_get(&frequency)&&frequency,
		"the architecture counter works before any clocksource"
	);
	if(frequency){
		cycles=frequency/1000?:1;
		check(
			kernel_panic_wait_counter(arch_panic_counter_read,frequency,cycles),
			"an early panic times a delay on the raw architecture counter"
		);
	}
	check(
		arch_reset_fallback_supported(),
		"the reboot fallback has a PSCI reset path"
	);
#else
	check(
		!arch_reset_fallback_supported(),
		"an architecture without a reboot reset reports none"
	);
#endif
	if(failed)log_error("panic self-test: %u failures",failed);
	else log_info("panic self-test: all %u checks passed",passed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	panic_reboot,"panic-reboot",
	"early panic counter and reset fallback",panic_selftest,SELFTEST_DEFAULT
);

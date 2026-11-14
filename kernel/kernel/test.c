/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The test runs a kernel command line asks for: which test init runs, and
 * that the machine shuts itself down once init is done, so a test harness
 * does not have to guess how long a boot takes.
 *
 */

#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<defines.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/reboot.h>
#include<kernel/task/task.h>
#include"test.h"

/* In order of precedence: the first one on the command line is the one run. */
static const struct{
	const char*option;
	const char*argument;
	/* The option's value goes to init as its next argument. */
	bool value;
	bool poweroff;
}kernel_test_modes[]={
	// the service manager booting as it would, then testing itself and powering off
	{"esysmgr_test","--esysmgr-test",false,true},
	{"desktop_app_e2e","--desktop-app-e2e",false,true},
	{"emulated_input_test","--emulated-input-test",false,true},
	{"fork_stress_test","--fork-stress",false,true},
	{"ipcbus_bench_test","--ipcbus-bench",false,true},
	// ipcbus_stress_test=SECONDS[,SCALE] instead of the default length and size
	{"ipcbus_stress_test","--ipcbus-stress",true,true},
	{"network_stress_test","--network-stress-test",false,true},
	{"network_test","--network-test",false,true},
	// the server stays up for its peer
	{"network_peer_server","--network-peer-server",false,false},
	{"network_peer_client","--network-peer-client",false,true},
	{"desktop_smoke_test","--desktop-smoke",false,true},
	{"bootlogo_handoff_test","--bootlogo-handoff",false,true},
	{"desktop_shell_input_test","--desktop-shell-input",false,true},
	{"desktop_pressure_test","--desktop-pressure",false,true},
	{"desktop_startup_test","--desktop-startup",false,true},
	{"package_test","--package-test",false,true},
	// network_sandbox_test=EDGE,TLS,TLSBAD: the ports of the servers on the host
	{"network_sandbox_test","--network-sandbox-test",true,true},
	// ktest_only=GROUP[,GROUP]...: those groups of ktest alone
	{"poweroff_after_test","--test",false,true},
};

static bool early_panic_test;
REGISTER_EARLY_CMDLINE(panic_early_test){
	.key="panic_early_test",
	.type=cmd_cb_bool,
	.target.boolean=&early_panic_test,
	.val_len=sizeof(early_panic_test),
};

bool kernel_test_early_panic(void){
	return early_panic_test;
}

/* Focused kernel-only runs must not spend a minute in userspace ktest. */
bool kernel_test_kernel_only(void){
	if(cmdline_lookup("kernel_only_test")<0)return false;
	/* Exercise the non-panic reboot path with no action notifier. */
	if(cmdline_lookup("reboot_no_action_test")>=0){
		log_info("kernel-only tests finished, rebooting without an action notifier");
		kern_reboot(REBOOT_REBOOT_WARM);
	}
	log_info("kernel-only tests finished, powering off");
	kern_reboot(REBOOT_POWER_OFF);
	return true;
}

bool kernel_test_init_args(char*argv[],size_t count,const char**mode){
	static char value[256];
	char init_path[128];
	bool poweroff=cmdline_lookup("poweroff_after_test")>=0;
	const char*direct_tests=cmdline_get_value(init_path,sizeof(init_path),"rdinit");
	*mode="";
	for(size_t index=0;index<ARRAY_SIZE(kernel_test_modes);index++){
		if(cmdline_lookup(kernel_test_modes[index].option)<0)continue;
		poweroff=poweroff||kernel_test_modes[index].poweroff;
		if(**mode)continue;
		*mode=kernel_test_modes[index].argument;
		if(count>2)argv[1]=(char*)kernel_test_modes[index].argument;
		if(count>3&&kernel_test_modes[index].value)
			argv[2]=(char*)cmdline_get_value(value,sizeof(value),kernel_test_modes[index].option);
		else if(count>3&&
			!strcmp(kernel_test_modes[index].option,"poweroff_after_test")&&
			cmdline_lookup("ktest_only")>=0){
			const char*groups=cmdline_get_value(value,sizeof(value),"ktest_only");
			if(direct_tests&&!strcmp(direct_tests,"/bin/ktests"))
				argv[1]=(char*)"--only";
			argv[2]=(char*)groups;
		}
	}
	return poweroff;
}

void kernel_test_power_off(void){
	// let anything init forked drain before pulling the power
	for(size_t i=0;i<100&&sched_runnable_count()>0;i++)task_msleep(10);
	task_msleep(50);
	log_info("tests finished, powering off");
	kern_reboot(REBOOT_POWER_OFF);
}

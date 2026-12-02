/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "tty-console-test"
#include<errno.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../tty/core/tty-private.h"

static int console_policy_test(void){
	static char saved[8192];
	static const struct{const char*line,*name;}cases[]={
		{"console=ttyS1,115200n8 console=ttyS0,9600","ttyS1"},
		{"console=ttyS0 console=ttyS1,115200","ttyS0"},
		{"xconsole=ttyS1 console=ttyS0,115200","ttyS0"},
		{"console=missing,9600 console=ttyS0","missing"},
		{"console= console=ttyS0",""},
		{"console console=ttyS0",""},
		{"loglevel=6",""},
	};
	device backends[4]={0};
	int result=0;
	cmdline_copy(saved,sizeof(saved));
	for(unsigned i=0;i<ARRAYLEN(cases);i++){
		char name[64];
		cmdline_set(cases[i].line,0);
		tty_console_requested(name,sizeof(name));
		if(strcmp(name,cases[i].name))result=EIO;
	}
	cmdline_set(saved,0);
	for(unsigned mask=0;mask<16;mask++){
		device*selected=mask&1?&backends[0]:NULL;
		device*boot=mask&2?&backends[1]:NULL;
		device*physical=mask&4?&backends[2]:NULL;
		device*first=mask&8?&backends[3]:NULL;
		device*expected=NULL;
		for(unsigned i=0;i<4;i++)if(mask&BIT(i)){expected=&backends[i];break;}
		if(tty_console_choose(selected,boot,physical,first)!=expected)result=EIO;
	}
	if(!result)log_debug("console policy: first value, comma options and 16 fallback combinations passed");
	return result;
}

REGISTER_DRIVER_SELFTEST(tty_console_policy,"tty-console-policy","TTY console selection policy",
	console_policy_test,SELFTEST_DEFAULT);

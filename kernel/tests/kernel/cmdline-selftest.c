/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<value.h>
#include<kernel/core/cmdline.h>
#include<kernel/tests/selftest.h>

#define CMDLINE_SELFTEST_BUFFER_SIZE 8192U

static char captured_value[CMDLINE_VALUE_MAX];

REGISTER_CMDLINE(cmdline_selftest_long){
	.key="cmdline_selftest_long=",
	.type=cmd_cb_str,
	.target.ptr=captured_value,
	.val_len=sizeof(captured_value),
};

static int cmdline_selftest(void){
	static char saved[CMDLINE_SELFTEST_BUFFER_SIZE];
	static char oversized[CMDLINE_SELFTEST_BUFFER_SIZE+128U];
	static const char prefix[]="cmdline_selftest_long=";
	static char argument[sizeof(prefix)+CMDLINE_VALUE_MAX];
	int r=0;
	cmdline_copy(saved,sizeof(saved));
	cmdline_set("first\tsecond\r\nthird",0);
	cmdline_append("fourth\vfifth",0);
	if(strcmp(cmdline_get(),"first second third fourth fifth"))r=EIO;
	memset(oversized,'x',sizeof(oversized));
	cmdline_set(oversized,sizeof(oversized));
	if(cmdline_get_length()!=CMDLINE_SELFTEST_BUFFER_SIZE-1U)r=EOVERFLOW;
	memcpy(argument,prefix,sizeof(prefix)-1);
	for(size_t i=0;i<CMDLINE_VALUE_MAX-1;i++)argument[sizeof(prefix)-1+i]='a'+i%26;
	argument[sizeof(prefix)+CMDLINE_VALUE_MAX-2]=0;
	cmdline_set(argument,0);
	cmdline_call_setup(INITDATA_CMDLINE);
	if(memcmp(captured_value,argument+sizeof(prefix)-1,CMDLINE_VALUE_MAX))r=EOVERFLOW;
	cmdline_set(saved,strlen(saved));
	return r;
}

REGISTER_DRIVER_SELFTEST(cmdline,"cmdline","kernel command line self test",cmdline_selftest,SELFTEST_DEFAULT);

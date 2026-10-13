/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/tests/selftest.h>

#define CMDLINE_SELFTEST_BUFFER_SIZE 8192U

static int cmdline_selftest(void){
	static char saved[CMDLINE_SELFTEST_BUFFER_SIZE];
	static char oversized[CMDLINE_SELFTEST_BUFFER_SIZE+128U];
	int r=0;
	cmdline_copy(saved,sizeof(saved));
	cmdline_set("first\tsecond\r\nthird",0);
	cmdline_append("fourth\vfifth",0);
	if(strcmp(cmdline_get(),"first second third fourth fifth"))r=EIO;
	memset(oversized,'x',sizeof(oversized));
	cmdline_set(oversized,sizeof(oversized));
	if(cmdline_get_length()!=CMDLINE_SELFTEST_BUFFER_SIZE-1U)r=EOVERFLOW;
	cmdline_set(saved,strlen(saved));
	return r;
}

REGISTER_DRIVER_SELFTEST(cmdline,"cmdline","kernel command line self test",cmdline_selftest,SELFTEST_DEFAULT);

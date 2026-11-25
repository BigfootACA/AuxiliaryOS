/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Linux capability ABI version regressions.
 */
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<unistd.h>
#include<sys/capability.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#define CAP_VERSION_2 0x20071026U
#define CAP_VERSION_3 0x20080522U

static uint64_t cap_word(const struct __user_cap_data_struct*caps,size_t field){
	const uint32_t*words=(const uint32_t*)caps;
	return (uint64_t)words[field+3]<<32|words[field];
}

static int cap_read(struct __user_cap_data_struct*caps){
	struct __user_cap_header_struct header={.version=CAP_VERSION_3,.pid=0};
	memset(caps,0,2*sizeof(*caps));
	return capget(&header,caps);
}

static int cap_v2_child(void){
	struct __user_cap_header_struct header={.version=CAP_VERSION_2,.pid=0};
	struct __user_cap_data_struct caps[2],saved[2];
	if(cap_read(saved))return 40;
	if(!(cap_word(saved,1)&(UINT64_C(1)<<CAP_SYSLOG)))return 41;
	memset(caps,0xa5,sizeof(caps));
	if(capget(&header,caps))return 42;
	if(!(cap_word(caps,1)&(UINT64_C(1)<<CAP_SYSLOG)))return 43;
	if(capset(&header,caps))return 44;
	header.version=CAP_VERSION_3;
	memset(caps,0,sizeof(caps));
	if(capget(&header,caps))return 45;
	if(cap_word(caps,1)!=cap_word(saved,1))return 46;
	return 0;
}

void test_review_cap_v2(void){
	int status=0;
	pid_t child=fork();
	if(!child)_exit(cap_v2_child());
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status))
		status=1;
	else status=WEXITSTATUS(status);
	check(status==0,"capget and capset honor both Linux capability ABI v2 words");
}

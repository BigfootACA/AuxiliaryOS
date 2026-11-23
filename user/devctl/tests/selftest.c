/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<ipcbus.h>

static int server_error,transport_error,seen_error;
static unsigned releases;
static bool error_flag;

static int test_read(int handle,const char*path,const char*name,const ipcbus_value*id,ipcbus_result*res){
	(void)handle;(void)id;
	if(strcmp(path,"/system/device")||strcmp(name,"Get")){errno=ENOENT;return -1;}
	res->status=-server_error;
	res->flags=error_flag?IPCBUS_MSGF_ERROR:0;
	if(transport_error){errno=transport_error;return -1;}
	return 0;
}

static void test_release(int handle,ipcbus_result*res){
	(void)handle;(void)res;
	releases++;
}

static const char*test_strerror(int error){
	seen_error=error;
	return strerror(error);
}

#define ipcbus_call_method test_read
#define ipcbus_result_release test_release
#define strerror test_strerror
#define main devctl_program_main
#include"../main.c"
#undef main
#undef strerror
#undef ipcbus_result_release
#undef ipcbus_call_method

int main(void){
	static const struct{int server,transport,expected;bool flagged;} cases[]={
		{EINVAL,0,EINVAL,false},{EBUSY,0,EBUSY,false},
		{0,EIO,EIO,false},{0,0,EIO,true},{0,0,ENOENT,false},
	};
	unsigned passed=0,failed=0;
	for(unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);i++)for(unsigned why_command=0;why_command<2;why_command++){
		server_error=cases[i].server;transport_error=cases[i].transport;error_flag=cases[i].flagged;
		releases=0;seen_error=0;
		int r=why_command?why("test-device"):show("test-device");
		if(r==1&&seen_error==cases[i].expected&&releases==1)passed++;
		else{failed++;printf("FAIL: devctl error case %u command %u errno %d releases %u\n",i,why_command,seen_error,releases);}
	}
	printf("devctl self test done: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}

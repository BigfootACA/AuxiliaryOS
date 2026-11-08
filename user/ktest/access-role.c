/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<unistd.h>
#include<sys/capability.h>
#include<sys/wait.h>
#include<ipcbus.h>
#include"access.h"

extern void ktest_check(bool ok,const char*what);

static int role_bus_probe(bool drop){
	if(drop){
		struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
		struct __user_cap_data_struct caps[2];
		if(capget(&header,caps))return 120;
		caps[0].effective&=~(1U<<19);
		caps[0].permitted&=~(1U<<19);
		if(capset(&header,caps))return 121;
	}
	int bus=ipcbus_create();
	ipcbus_result reply={0};
	int64_t start=0;
	if(bus<0||ipcbus_read_property(bus,"/kernel/task/1","Identity",&reply)<0)return 122;
	bool good=ipcbus_view_int(ipcbus_view_get(reply.value,"start_ns"),&start);
	ipcbus_result_release(bus,&reply);
	if(!good)return 123;
	unsigned int failed=0;
	const char*properties[]={"Maps","Registers"};
	for(unsigned int i=0;i<2;i++){
		errno=0;
		int r=ipcbus_read_property(bus,"/kernel/task/1",properties[i],&reply);
		if(r>=0||errno!=EACCES)failed|=1U<<i;
		ipcbus_result_release(bus,&reply);
	}
	uintptr_t address=0;
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_value_set(args,"start_ns",ipcbus_value_int(start));
	ipcbus_value_set(args,"address",ipcbus_value_blob(&address,sizeof(address)));
	ipcbus_value_set(args,"length",ipcbus_value_int(0));
	int r=ipcbus_call_method(bus,"/kernel/task/1","ReadMemory",args,&reply);
	if((r<0?errno:-reply.status)!=EACCES)failed|=4U;
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
	int fd=open("/proc/1/mem",O_RDONLY);
	if(fd>=0||errno!=EACCES)failed|=8U;
	if(fd>=0)close(fd);
	ipcbus_destroy(bus);
	return (int)failed;
}

static void test_access_role(void){
	for(unsigned int drop=0;drop<2;drop++){
		int status;
		pid_t child=fork();
		if(!child)_exit(role_bus_probe(drop));
		bool ended=child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status);
		unsigned int failures=ended?(unsigned int)WEXITSTATUS(status):255;
		ktest_check(!(failures&1U),"role-NONE root cannot read a manager's Maps property");
		ktest_check(!(failures&2U),"role-NONE root cannot read a manager's Registers property");
		ktest_check(!(failures&4U),"role-NONE root cannot call ReadMemory on a manager");
		ktest_check(!(failures&8U),"role-NONE root cannot open a manager's proc memory");
	}
}
KTEST_ACCESS(role_access,"access-role",test_access_role);

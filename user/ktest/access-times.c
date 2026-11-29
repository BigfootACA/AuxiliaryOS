/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<sys/capability.h>
#include<syscall.h>
#include<sys/syscall.h>
#include"access.h"

extern void ktest_check(bool ok,const char*what);

#define UTIME_NOW 0x3fffffff
#define UTIME_OMIT 0x3ffffffe

static int set_times(int fd,const char*path,const struct timespec*values){
	intn_t result=syscall(SYS_utimensat,(uintn_t)(intn_t)fd,(uintn_t)path,
		(uintn_t)values,0,0,0);
	if(result<0){errno=(int)-result;return -1;}
	return (int)result;
}

static bool times_as_user(const char*path,bool writable){
	int status;
	pid_t child=fork();
	if(!child){
		struct timespec explicit[2]={{.tv_sec=123},{.tv_sec=456}};
		struct timespec now[2]={{.tv_nsec=UTIME_NOW},{.tv_nsec=UTIME_NOW}};
		struct timespec omit[2]={{.tv_nsec=UTIME_OMIT},{.tv_nsec=UTIME_OMIT}};
		if(setresuid(1000,1000,1000))_exit(120);
		if(set_times(AT_FDCWD,path,explicit)!=-1||errno!=EPERM)_exit(121);
		if(writable){
			if(set_times(AT_FDCWD,path,NULL)||
				set_times(AT_FDCWD,path,now))_exit(122);
		}else{
			if(set_times(AT_FDCWD,path,NULL)!=-1||errno!=EACCES)_exit(123);
			if(set_times(AT_FDCWD,path,now)!=-1||errno!=EACCES)_exit(124);
		}
		if(set_times(AT_FDCWD,path,omit))_exit(125);
		_exit(0);
	}
	return child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

void test_access_times(void){
	const char*path="/tmp/ktest-time-access";
	int fd=open(path,O_CREAT|O_TRUNC|O_RDWR,0600);
	ktest_check(fd>=0,"create a timestamp permission fixture");
	if(fd<0)return;
	close(fd);
	ktest_check(!chmod(path,0600)&&times_as_user(path,false),
		"timestamp changes require ownership or write permission for now");
	ktest_check(!chmod(path,0666)&&times_as_user(path,true),
		"write permission permits current time but not explicit timestamps");
	struct timespec values[2]={{.tv_sec=123},{.tv_sec=456}};
	ktest_check(!chown(path,1000,1000)&&!chmod(path,0400),
		"assign the readonly timestamp fixture owner");
	int status;
	pid_t child=fork();
	if(!child)_exit(setresuid(1000,1000,1000)||
		set_times(AT_FDCWD,path,values)?1:0);
	ktest_check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"the file owner can set explicit timestamps without write permission");
	child=fork();
	if(!child){
		struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
		struct __user_cap_data_struct caps[2];
		if(capget(&header,caps))_exit(120);
		caps[0].effective&=~(1U<<CAP_FOWNER);
		if(capset(&header,caps))_exit(121);
		_exit(set_times(AT_FDCWD,path,values)<0&&errno==EPERM?0:122);
	}
	ktest_check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"root needs CAP_FOWNER to set another owner's explicit timestamps");
	unlink(path);
}
KTEST_ACCESS(times_access,"access-times",test_access_times);

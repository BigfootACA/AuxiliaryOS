/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdio.h>
#include<unistd.h>
#include<sys/wait.h>
#include"access.h"

extern void ktest_check(bool ok,const char*what);

static void test_access_proc(void){
	char path[96];
	int status;
	snprintf(path,sizeof(path),"/proc/%d/ns/uts",getpid());
	pid_t child=fork();
	if(!child){
		char link[64];
		if(setresuid(1000,1000,1000))_exit(120);
		int fd=open(path,O_RDONLY);
		if(fd>=0){close(fd);_exit(121);}
		if(errno!=EACCES)_exit(122);
		if(readlink(path,link,sizeof(link))>=0||errno!=EACCES)_exit(123);
		fd=open("/proc/self/ns/uts",O_RDONLY);
		if(fd<0||readlink("/proc/self/ns/uts",link,sizeof(link))<0)_exit(124);
		close(fd);
		_exit(0);
	}
	ktest_check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"proc namespace open and readlink require ptrace read access");
}
KTEST_ACCESS(proc_access,"access-proc",test_access_proc);

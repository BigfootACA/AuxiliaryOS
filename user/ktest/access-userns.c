/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<sched.h>
#include<unistd.h>
#include<sys/wait.h>
#include"access.h"
#include"access-clone.h"

extern void ktest_check(bool ok,const char*what);

static int userns_probe(unsigned int operation){
	if(operation==0)return unshare(CLONE_NEWUSER)<0&&errno==EINVAL?0:1;
	if(operation==1){
		int fd=open("/proc/self/ns/user",O_RDONLY);
		if(fd<0)return 2;
		bool good=setns(fd,CLONE_NEWUSER)<0&&errno==EINVAL;
		close(fd);
		return good?0:3;
	}
	intn_t child=operation==2?access_clone3(CLONE_NEWUSER,NULL):
		syscall(SYS_clone,CLONE_NEWUSER|SIGCHLD,0,0,0,0,0);
	if(!child)_exit(0);
	if(child>0){(void)waitpid((pid_t)child,NULL,0);return 4;}
	return child==-EINVAL?0:5;
}

static void test_access_userns(void){
	for(unsigned int operation=0;operation<4;operation++){
		int status;
		pid_t child=fork();
		if(!child)_exit(userns_probe(operation));
		ktest_check(child>0&&waitpid(child,&status,0)==child&&
			WIFEXITED(status)&&!WEXITSTATUS(status),
			"user namespaces reject creation and entry until credential mappings exist");
	}
}
KTEST_ACCESS(userns_access,"access-userns",test_access_userns);

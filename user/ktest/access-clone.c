/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<sched.h>
#include<unistd.h>
#include<sys/wait.h>
#include"access.h"
#include"access-clone.h"

extern void ktest_check(bool ok,const char*what);

static int clone_probe(bool legacy,bool sharing){
	uint64_t flags=sharing?(CLONE_FS|CLONE_NEWNS):CLONE_NEWUTS;
	int expected=sharing?EINVAL:EPERM;
	if(!sharing&&setresuid(1000,1000,1000))return 120;
	intn_t child=legacy?syscall(SYS_clone,(uintn_t)(flags|SIGCHLD),0,0,0,0,0):
		access_clone3(flags,NULL);
	if(!child)_exit(0);
	if(child>0){(void)waitpid((pid_t)child,NULL,0);return 121;}
	return child==-expected?0:122;
}

static void test_access_clone(void){
	for(unsigned int operation=0;operation<4;operation++){
		int status;
		bool sharing=(operation&2)!=0;
		pid_t child=fork();
		if(!child)_exit(clone_probe((operation&1)!=0,sharing));
		ktest_check(child>0&&waitpid(child,&status,0)==child&&
			WIFEXITED(status)&&!WEXITSTATUS(status),sharing?
			"clone and clone3 reject CLONE_FS with a new mount namespace":
			"clone and clone3 require CAP_SYS_ADMIN to create namespaces");
	}
}
KTEST_ACCESS(clone_access,"access-clone",test_access_clone);

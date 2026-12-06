/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<errno.h>
#include<linux/audit.h>
#include<linux/filter.h>
#include<linux/seccomp.h>
#include<stdc/syscall.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<unistd.h>
#include<pthread.h>
#include<sched.h>
#include"access-clone.h"

#if defined(__x86_64__)
#define NR_SECCOMP 317
#define NR_GETPID 39
#define NR_PRCTL 157
#define FILTER_ARCH AUDIT_ARCH_X86_64
#elif defined(__arm__)
#define NR_SECCOMP 383
#define NR_GETPID 20
#define NR_PRCTL 172
#define FILTER_ARCH AUDIT_ARCH_ARM
#elif defined(__aarch64__)
#define NR_SECCOMP 277
#define NR_GETPID 172
#define NR_PRCTL 167
#define FILTER_ARCH AUDIT_ARCH_AARCH64
#elif __riscv_xlen==64
#define NR_SECCOMP 277
#define NR_GETPID 172
#define NR_PRCTL 167
#define FILTER_ARCH AUDIT_ARCH_RISCV64
#else
#define NR_SECCOMP 277
#define NR_GETPID 172
#define NR_PRCTL 167
#define FILTER_ARCH AUDIT_ARCH_RISCV32
#endif

#define STMT(c,kval) {c,0,0,kval}
#define JUMP(c,kval,t,f) {c,t,f,kval}
extern void ktest_check(bool ok,const char*what);

static long load(struct sock_filter*filter,unsigned short len,unsigned flags){
	struct sock_fprog prog={len,filter};
	return syscall(NR_SECCOMP,SECCOMP_SET_MODE_FILTER,flags,&prog,0,0,0);
}

static bool nnp(void){return prctl(PR_SET_NO_NEW_PRIVS,1UL,0UL,0UL,0UL)==0;}

static bool unused_prctl_args(void){
	struct sock_filter allow[]={STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW)};
	struct sock_fprog prog={1,allow};
	if(prctl(PR_GET_SECCOMP,1UL,2UL,3UL,4UL)!=0||!nnp())return false;
	if(prctl(PR_SET_SECCOMP,SECCOMP_MODE_FILTER,&prog,3UL,4UL))return false;
	if(prctl(PR_GET_SECCOMP,1UL,2UL,3UL,4UL)!=SECCOMP_MODE_FILTER)return false;
	return !prctl(PR_SET_SECCOMP,SECCOMP_MODE_FILTER,&prog)&&
		prctl(PR_GET_SECCOMP)==SECCOMP_MODE_FILTER;
}

static bool prerequisites(void){
	struct sock_filter allow[]={STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW)};
	uint32_t action=SECCOMP_RET_ERRNO;
	if(prctl(PR_GET_SECCOMP,0UL,0UL,0UL,0UL)!=0||load(allow,1,0)!=-EACCES)return false;
	if(!nnp()||load(allow,1,SECCOMP_FILTER_FLAG_TSYNC)!=-EINVAL)return false;
	if(syscall(NR_SECCOMP,SECCOMP_SET_MODE_STRICT,0,0,0,0,0)!=-EINVAL)return false;
	if(syscall(NR_SECCOMP,SECCOMP_GET_ACTION_AVAIL,0,&action,0,0,0))return false;
	action=SECCOMP_RET_TRAP;
	if(syscall(NR_SECCOMP,SECCOMP_GET_ACTION_AVAIL,0,&action,0,0,0)!=-EOPNOTSUPP)return false;
	if(load(allow,1,0)||prctl(PR_GET_SECCOMP,0UL,0UL,0UL,0UL)!=2)return false;
	char status[2048];
	FILE*file=fopen("/proc/self/status","r");
	if(!file)return false;
	size_t size=fread(status,1,sizeof(status)-1,file);
	fclose(file);
	status[size]=0;
	if(!strstr(status,"Seccomp:\t2\n")||!strstr(status,"Seccomp_filters:\t1\n"))return false;
	return prctl(PR_SET_NO_NEW_PRIVS,0UL,0UL,0UL,0UL)==-1&&errno==EINVAL;
}

static bool invalid_filters(void){
	struct sock_filter code[]={STMT(BPF_LD|BPF_W|BPF_ABS,0),STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW)};
	struct sock_fprog prog={1,(void*)1};
	if(!nnp())return false;
	if(load(code,0,0)!=-EINVAL||load(code,4097,0)!=-EINVAL)return false;
	if(syscall(NR_SECCOMP,1,0,1,0,0,0)!=-EFAULT)return false;
	if(syscall(NR_SECCOMP,1,0,&prog,0,0,0)!=-EFAULT)return false;
	if(load(code,1,0)!=-EINVAL)return false;
	code[0].k=64;
	if(load(code,2,0)!=-EINVAL)return false;
	code[0].k=1;
	if(load(code,2,0)!=-EINVAL)return false;
	code[0]=(struct sock_filter)STMT(BPF_JMP|BPF_JA,0xffffffffU);
	if(load(code,2,0)!=-EINVAL)return false;
	code[0]=(struct sock_filter)JUMP(BPF_JMP|BPF_JEQ|BPF_K,0,1,0);
	if(load(code,2,0)!=-EINVAL)return false;
	code[0]=(struct sock_filter)STMT(BPF_LDX|BPF_IMM,0);
	if(load(code,2,0)!=-EINVAL)return false;
	code[0]=(struct sock_filter)STMT(BPF_RET|BPF_K,SECCOMP_RET_TRAP);
	return load(code,2,0)==-EINVAL&&prctl(PR_GET_SECCOMP,0UL,0UL,0UL,0UL)==0;
}

int ktest_seccomp_exec_probe(void){
	return syscall(NR_GETPID,0,0,0,0,0,0)==-EACCES&&
		prctl(PR_GET_SECCOMP,0UL,0UL,0UL,0UL)==2&&
		prctl(PR_GET_NO_NEW_PRIVS,0UL,0UL,0UL,0UL)==1?0:1;
}

static bool errno_and_inherit(void){
	struct sock_filter code[]={
		STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,arch)),
		JUMP(BPF_JMP|BPF_JEQ|BPF_K,FILTER_ARCH,1,0),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|EPERM),
		STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,nr)),
		JUMP(BPF_JMP|BPF_JEQ|BPF_K,NR_GETPID,0,1),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|EACCES),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW),
	};
	struct sock_filter allow[]={STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW)};
	int status=0;
	if(!nnp()||load(code,sizeof(code)/sizeof(*code),0))return false;
	code[5].k=SECCOMP_RET_ALLOW;
	if(syscall(NR_GETPID,0,0,0,0,0,0)!=-EACCES||load(allow,1,0))return false;
	if(syscall(NR_GETPID,0,0,0,0,0,0)!=-EACCES)return false;
	pid_t child=fork();
	if(!child){
		char*argv[]={"ktest","--seccomp-exec-probe",NULL};
		if(ktest_seccomp_exec_probe())_exit(2);
		execv("/usr/bin/ktest",argv);
		_exit(3);
	}
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool default_deny(void){
	struct sock_filter code[]={
		STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,args[0])),
		STMT(BPF_ALU|BPF_AND|BPF_K,0xffffff00U),
		JUMP(BPF_JMP|BPF_JEQ|BPF_K,0x12345600,0,1),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|ENOSYS),
	};
	if(!nnp()||load(code,5,0))return false;
	bool ok=syscall(NR_GETPID,0x12345678,0,0,0,0,0)>0&&
		syscall(NR_GETPID,0,0,0,0,0,0)==-ENOSYS;
	/* _exit's first argument also supplies the allow-list token. */
	_exit(ok?0x12345600:0x12345601);
}

static bool errno_values(void){
	struct sock_filter code[]={
		STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,nr)),
		JUMP(BPF_JMP|BPF_JEQ|BPF_K,NR_GETPID,0,1),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW),
	};
	struct sock_fprog prog={4,code};
	if(!nnp()||prctl(PR_SET_SECCOMP,SECCOMP_MODE_FILTER,&prog,0UL,0UL))return false;
	if(syscall(NR_GETPID,0,0,0,0,0,0)!=0)return false;
	code[2].k=SECCOMP_RET_ERRNO|0xffff;
	if(load(code,4,0)||syscall(NR_GETPID,0,0,0,0,0,0)!=-4095)return false;
	code[2].k=SECCOMP_RET_ERRNO|EBUSY;
	return !load(code,4,0)&&syscall(NR_GETPID,0,0,0,0,0,0)==-EBUSY;
}

static bool chain_limit(void){
	struct sock_filter*code=calloc(4096,sizeof(*code));
	if(!code)return false;
	for(unsigned i=0;i<4096;i++)code[i]=(struct sock_filter)STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW);
	bool ok=nnp();
	struct sock_filter deny[]={
		STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,nr)),
		JUMP(BPF_JMP|BPF_JEQ|BPF_K,NR_GETPID,0,1),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|EACCES),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW),
	};
	ok=ok&&!load(deny,4,0);
	for(unsigned i=0;ok&&i<7;i++)ok=load(code,4096,0)==0;
	ok=ok&&load(code,4096,0)==-ENOMEM&&syscall(NR_GETPID,0,0,0,0,0,0)==-EACCES;
	free(code);
	return ok;
}

static bool self_lockout(void){
	struct sock_filter code[]={
		STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,nr)),
		JUMP(BPF_JMP|BPF_JEQ|BPF_K,NR_SECCOMP,1,0),
		JUMP(BPF_JMP|BPF_JEQ|BPF_K,NR_PRCTL,0,1),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|EPERM),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW),
	};
	struct sock_filter allow[]={STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW)};
	return nnp()&&!load(code,5,0)&&load(allow,1,0)==-EPERM&&
		syscall(NR_PRCTL,PR_GET_SECCOMP,0,0,0,0,0)==-EPERM;
}

static void*thread_filter_probe(void*arg){
	(void)arg;
	return (void*)(uintptr_t)ktest_seccomp_exec_probe();
}

static bool clone_inherit(void){
	struct sock_filter code[]={
		STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,nr)),
		JUMP(BPF_JMP|BPF_JEQ|BPF_K,NR_GETPID,0,1),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|EACCES),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW),
	};
	pthread_t thread;
	void*result=(void*)1;
	int status;
	if(!nnp()||load(code,4,0)||pthread_create(&thread,NULL,thread_filter_probe,NULL))return false;
	if(pthread_join(thread,&result)||result)return false;
	intn_t child=access_clone3(0,NULL);
	if(!child)_exit(ktest_seccomp_exec_probe());
	return child>0&&waitpid((pid_t)child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

typedef struct sibling_probe{bool ready,release,ok;}sibling_probe;
static void*sibling_main(void*arg){
	sibling_probe*probe=arg;
	__atomic_store_n(&probe->ready,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&probe->release,__ATOMIC_ACQUIRE))sched_yield();
	probe->ok=syscall(NR_GETPID,0,0,0,0,0,0)>0&&prctl(PR_GET_SECCOMP,0UL,0UL,0UL,0UL)==0;
	return NULL;
}

static bool thread_independence(void){
	pthread_t thread;
	sibling_probe probe={0};
	struct sock_filter code[]={
		STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,nr)),
		JUMP(BPF_JMP|BPF_JEQ|BPF_K,NR_GETPID,0,1),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|EACCES),
		STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW),
	};
	if(pthread_create(&thread,NULL,sibling_main,&probe))return false;
	while(!__atomic_load_n(&probe.ready,__ATOMIC_ACQUIRE))sched_yield();
	bool ok=nnp()&&!load(code,4,0)&&syscall(NR_GETPID,0,0,0,0,0,0)==-EACCES;
	__atomic_store_n(&probe.release,true,__ATOMIC_RELEASE);
	return !pthread_join(thread,NULL)&&ok&&probe.ok;
}

static bool isolated(bool(*test)(void),int expected){
	int status=0;
	pid_t child=fork();
	if(!child)_exit(test()?0:1);
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==expected;
}

void test_seccomp(void){
	ktest_check(isolated(unused_prctl_args,0),"seccomp: prctl ignores unused registers and accepts short forms");
	ktest_check(isolated(prerequisites,0),"seccomp: no_new_privs, mode and supported operations");
	ktest_check(isolated(invalid_filters,0),"seccomp: malformed filters fail without installing state");
	ktest_check(isolated(errno_and_inherit,0),"seccomp: native arch/nr, copied filter, stacking, fork and exec");
	ktest_check(isolated(default_deny,0),"seccomp: arguments allow listed calls and deny the default path");
	ktest_check(isolated(errno_values,0),"seccomp: prctl load, errno zero/clamp and newest filter precedence");
	ktest_check(isolated(chain_limit,0),"seccomp: bound total instructions and retain filters on failed load");
	ktest_check(isolated(self_lockout,0),"seccomp: filters can deny prctl and further filter loading");
	ktest_check(isolated(clone_inherit,0),"seccomp: CLONE_THREAD and clone3 inherit restrictions");
	ktest_check(isolated(thread_independence,0),"seccomp: existing sibling threads retain their own filters");
}

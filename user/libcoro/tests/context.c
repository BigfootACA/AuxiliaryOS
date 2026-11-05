/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro.h>
#include<errno.h>
#include<netdb.h>
#include<stdio.h>
#include<stdlib.h>
#include<fcntl.h>
#include<unistd.h>
#include<string.h>
#include<sys/wait.h>
#include<syscall.h>
#include<signal.h>
#include<sys/resource.h>
#include"../context.h"

static coro_context caller,child;
static coro_stack stack;
static unsigned switches;
static unsigned child_fp;
static coro_frame error_caller,error_child;
extern int coro_register_test(coro_context*from,coro_context*to);
extern int coro_altstack_test(void);
extern int coro_scheduler_test(void);
extern int coro_bus_sync_test(void);
extern int coro_process_file_test(void);
extern int coro_http_test(void);
extern int coro_native_abi_test(void);

static int telnet_login_helper(void){
	for(int fd=3;fd<1024;fd++)if(fcntl(fd,F_GETFD)>=0){
		fprintf(stderr,"FAIL: login inherited descriptor %d\n",fd);
		return 125;
	}
	const char ready[]="TELNET-READY\n";
	if(write(STDOUT_FILENO,ready,sizeof(ready)-1)!=(ssize_t)(sizeof(ready)-1))return 1;
	for(;;){
		char byte;
		ssize_t got=read(STDIN_FILENO,&byte,1);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)return 0;
		if(write(STDOUT_FILENO,&byte,1)!=1)return 1;
	}
}

static unsigned fp_get(void){
	unsigned value;
#if defined(__aarch64__)
	unsigned long wide;
	__asm__ volatile("mrs %0,fpcr":"=r"(wide));
	value=wide;
#elif defined(__x86_64__)
	__asm__ volatile("stmxcsr %0":"=m"(value));
#elif defined(__ARM_FP)
	__asm__ volatile("vmrs %0,fpscr":"=r"(value));
#elif defined(__riscv_flen)
	__asm__ volatile("frcsr %0":"=r"(value));
#else
	value=0;
#endif
	return value;
}

static void fp_set(unsigned value){
#if defined(__aarch64__)
	__asm__ volatile("msr fpcr,%0"::"r"((unsigned long)value));
#elif defined(__x86_64__)
	__asm__ volatile("ldmxcsr %0"::"m"(value));
#elif defined(__ARM_FP)
	__asm__ volatile("vmsr fpscr,%0"::"r"(value));
#elif defined(__riscv_flen)
	__asm__ volatile("fscsr %0"::"r"(value));
#else
	(void)value;
#endif
}

static void entry(void*arg){
	if(arg!=&stack)abort();
	for(;;){
		fp_set(child_fp);
		switches++;
		__coro_context_switch(&child,&caller);
		if(fp_get()!=child_fp)abort();
	}
}

static int guard_test(void*address){
	int status;
	pid_t pid=fork();
	if(pid<0)return -1;
	if(!pid){*(volatile char*)address=1;_exit(0);}
	if(waitpid(pid,&status,0)!=pid)return -1;
	return WIFSIGNALED(status)&&WTERMSIG(status)==11?0:-1;
}

static int fatal_root(void*arg){
	(void)arg;
	raise(SIGSEGV);
	return -EIO;
}

static int fatal_test(void){
	int status;
	pid_t child=fork();
	if(!child){coro_run(NULL,fatal_root,NULL);_exit(125);}
	return child<0||waitpid(child,&status,0)!=child||
		!WIFSIGNALED(status)||WTERMSIG(status)!=SIGSEGV;
}

static void error_entry(void*arg){
	(void)arg;
	for(;;){
		errno=EIO;
		h_errno=HOST_NOT_FOUND;
		__coro_switch(&error_child,&error_caller);
		if(errno!=EIO||h_errno!=HOST_NOT_FOUND)abort();
	}
}

int main(int argc,char**argv){
	if(argc>1&&!strcmp(argv[1],"--http-test"))return coro_http_test();
	if(argc>1&&!strcmp(argv[1],"--process-test"))return coro_process_file_test();
	if(argc>1&&!strcmp(argv[1],"--native-test"))return coro_native_abi_test();
	if(argc>1&&!strcmp(argv[1],"--fatal-test"))return fatal_test();
	if(getenv("CORO_TELNET_LOGIN"))return telnet_login_helper();
	if(argc>1&&!strcmp(argv[1],"--altstack-default")){
		stack_t s;
		return sigaltstack(NULL,&s)<0||s.ss_sp||s.ss_size||s.ss_flags!=SS_DISABLE;
	}
	if(argc>1&&!strcmp(argv[1],"--child-exit"))return 23;
	if(argc>1&&!strcmp(argv[1],"--child-fd-clean")){
		for(int fd=3;fd<1024;fd++)if(fcntl(fd,F_GETFD)>=0)return 125;
		return 23;
	}
	if(argc>1&&!strcmp(argv[1],"--child-background")){
		pid_t child=fork();
		if(child<0)return 125;
		if(!child){sleep(100);_exit(0);}
		printf("%d\n",child);
		return 23;
	}
	if(argc>1&&!strcmp(argv[1],"--child-sleep")){sleep(100);return 0;}
	unsigned original=fp_get(),fp;
	child_fp=original;
#if defined(__aarch64__)||defined(__ARM_FP)
	fp=(original&~(3U<<22))|(1U<<22);
#elif defined(__x86_64__)
	fp=(original&~(3U<<13))|(1U<<13);
#elif defined(__riscv_flen)
	fp=(original&~(7U<<5))|(2U<<5);
#else
	fp=original;
#endif
	if(coro_supported()<0||__coro_stack_create(&stack,CORO_STACK_DEFAULT)<0){
		printf("FAIL: coro context setup (errno %d)\n",errno);return 1;
	}
	__coro_context_init(&child,&stack,entry,&stack);
	int failed=0;
	failed|=coro_native_abi_test();
	if(fatal_test()){
		printf("FAIL: runtime fatal handler did not preserve SIGSEGV\n");
		failed=1;
	}
	int priority=getpriority(PRIO_PROCESS,0);
	if(errno||priority< -20||priority>19||
		setpriority(PRIO_PROCESS,0,priority)||
		getpriority(PRIO_PROCESS,0)!=priority||errno){
		printf("FAIL: native priority syscalls preserve the current priority\n");
		failed=1;
	}
	for(unsigned i=0;i<100000;i++){
		fp_set(fp);
		if(coro_register_test(&caller,&child)||fp_get()!=fp)failed=1;
	}
	fp_set(original);
	__coro_context_init(&error_child.context,&stack,error_entry,NULL);
	for(unsigned i=0;i<100;i++){
		errno=ERANGE;
		h_errno=TRY_AGAIN;
		__coro_switch(&error_caller,&error_child);
		if(errno!=ERANGE||h_errno!=TRY_AGAIN)failed=1;
	}
	failed|=switches!=100000||guard_test(stack.mapping)||
		guard_test((char*)stack.base+stack.size);
	__coro_stack_destroy(&stack);
	if(stack.mapping||stack.length)failed=1;
	failed|=coro_altstack_test();
	failed|=coro_scheduler_test();
	failed|=coro_bus_sync_test();
	failed|=coro_process_file_test();
	failed|=coro_http_test();
	if(
#if defined(__x86_64__)
		syscall(244,0,0,0,0,0,0)!=-ENOSYS
#else
		0
#endif
	){
		printf("FAIL: unknown native syscall aliased an internal id\n");
		failed=1;
	}
	printf("coro context: %s (%u switches)\n",failed?"FAIL":"PASS",switches);
	return failed;
}

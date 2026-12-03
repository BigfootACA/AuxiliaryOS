/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdint.h>
#include<stddef.h>
#include<syscall.h>
#include<pthread.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include"../context.h"

static_assert(offsetof(stack_t,ss_flags)==sizeof(void*),"stack flags ABI");
static_assert(offsetof(stack_t,ss_size)==2*sizeof(void*),"stack size ABI");
static_assert(sizeof(stack_t)==3*sizeof(void*),"stack ABI size");

static stack_t alternate;
static volatile sig_atomic_t handled,failed,nested;
extern void coro_stack_fault(void*address);
typedef struct stack_context{
	uintptr_t flags,link;
	stack_t stack;
}stack_context;

static void handler(int sig,siginfo_t*info,void*context){
	char local;
	stack_t current,off={.ss_flags=SS_DISABLE};
	stack_context*saved=context;
	if(!saved||saved->stack.ss_sp!=alternate.ss_sp||saved->stack.ss_size!=alternate.ss_size)failed=1;
#ifdef __riscv_flen
	unsigned mode=2U<<5;
	__asm__ volatile("fscsr %0"::"r"(mode));
#endif
	if(sig!=SIGUSR1||!info||info->si_signo!=sig)failed=1;
	if((uintptr_t)&local<(uintptr_t)alternate.ss_sp||
		(uintptr_t)&local>=(uintptr_t)alternate.ss_sp+alternate.ss_size)failed=1;
	if(sigaltstack(NULL,&current)<0||!(current.ss_flags&SS_ONSTACK))failed=1;
	if(sigaltstack(&off,NULL)!=-1||errno!=EPERM)failed=1;
	handled++;
	if(!nested){nested=1;raise(SIGUSR1);}
#if defined(__riscv_flen) && __riscv_flen == 64
	__asm__ volatile("fcvt.d.w f0,zero;fcvt.d.w f31,zero":::"f0","f31");
#elif defined(__riscv_flen) && __riscv_flen == 32
	__asm__ volatile("fcvt.s.w f0,zero;fcvt.s.w f31,zero":::"f0","f31");
#endif
}

static void fault_handler(int sig,siginfo_t*info,void*context){
	char local;
	(void)context;
	if(sig!=SIGSEGV||!info||!info->si_addr)_exit(10);
	if((uintptr_t)&local<(uintptr_t)alternate.ss_sp||
		(uintptr_t)&local>=(uintptr_t)alternate.ss_sp+alternate.ss_size)_exit(11);
	write(1,"coro alternate guard report: PASS\n",34);
	_exit(42);
}

static void autodisarm_handler(int sig){
	stack_t current,off={.ss_flags=SS_DISABLE};
	(void)sig;
	if(sigaltstack(NULL,&current)<0||current.ss_flags!=SS_DISABLE)failed=1;
	if(sigaltstack(&off,NULL)<0)failed=1;
}

static int test_fault(coro_stack*stack){
	int status;
	pid_t child=fork();
	if(child<0)return 1;
	if(!child){
		struct sigaction action={.sa_sigaction=fault_handler,.sa_flags=SA_SIGINFO|SA_ONSTACK};
		sigemptyset(&action.sa_mask);
		if(sigaction(SIGSEGV,&action,NULL)<0)_exit(12);
		coro_stack_fault(stack->base);
		_exit(13);
	}
	return waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status)!=42;
}

static void*thread_stack(void*arg){
	(void)arg;
	stack_t current;
	return (void*)(uintptr_t)(sigaltstack(NULL,&current)<0||current.ss_sp||
		current.ss_size||current.ss_flags!=SS_DISABLE);
}

static int lifecycle(void){
	pid_t child=fork();
	if(child<0)return 1;
	if(!child){
		char*args[]={"coro-selftest","--altstack-default",NULL};
		execve("/bin/coro-selftest",args,NULL);
		_exit(127);
	}
	int status;
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))return 1;
#if !defined(__riscv)
	pthread_t thread;
	void*result=NULL;
	if(pthread_create(&thread,NULL,thread_stack,NULL)||pthread_join(thread,&result)||result)return 1;
#else
	(void)thread_stack;
#endif
	stack_t current;
	return sigaltstack(NULL,&current)<0||current.ss_sp!=alternate.ss_sp||current.ss_size!=alternate.ss_size;
}

int coro_altstack_test(void){
	coro_stack stack;
	stack_t old,off={.ss_flags=SS_DISABLE};
	struct sigaction action={.sa_sigaction=handler,.sa_flags=SA_SIGINFO|SA_ONSTACK|SA_NODEFER},previous;
	if(__coro_stack_create(&stack,SIGSTKSZ)<0)return 1;
	alternate=(stack_t){.ss_sp=stack.base,.ss_size=stack.size};
	if(sigaltstack(&alternate,&old)<0)return 1;
	stack_t queried;
	if(sigaltstack(NULL,&queried)<0||queried.ss_sp!=alternate.ss_sp||
		queried.ss_size!=alternate.ss_size||queried.ss_flags)failed=1;
	stack_t mode=alternate;
	mode.ss_flags=SS_ONSTACK;
	if(sigaltstack(&mode,NULL)<0)failed=1;
	mode.ss_flags=SS_ONSTACK|SS_DISABLE;
	if(sigaltstack(&mode,NULL)!=-1||errno!=EINVAL)failed=1;
	mode.ss_flags=4;
	if(sigaltstack(&mode,NULL)!=-1||errno!=EINVAL)failed=1;
	sigemptyset(&action.sa_mask);
#if defined(__riscv)
	unsigned original;
	__asm__ volatile("frcsr %0":"=r"(original));
#endif
	if(sigaction(SIGUSR1,&action,&previous)<0)failed=1;
#if defined(__riscv)
	extern int coro_signal_fp_test(pid_t pid,int sig);
	if(coro_signal_fp_test(getpid(),SIGUSR1))failed=1;
#else
	if(raise(SIGUSR1)<0)failed=1;
#endif
#if defined(__riscv)
	unsigned restored_fp;
	__asm__ volatile("frcsr %0":"=r"(restored_fp));
	if(restored_fp!=original)failed=1;
#endif
	if(handled!=2)failed=1;
	if(test_fault(&stack))failed=1;
	if(lifecycle())failed=1;
	stack_t small=alternate;
	small.ss_size=1;
	if(sigaltstack(&small,NULL)!=-1||errno!=ENOMEM)failed=1;
	if(sigaltstack((const stack_t*)1,NULL)!=-1||errno!=EFAULT)failed=1;
	action.sa_handler=autodisarm_handler;
	action.sa_flags=SA_ONSTACK;
	alternate.ss_flags=SS_AUTODISARM;
	if(sigaction(SIGUSR1,&action,NULL)<0||sigaltstack(&alternate,NULL)<0||raise(SIGUSR1)<0)failed=1;
	stack_t restored;
	if(sigaltstack(NULL,&restored)<0||(unsigned)restored.ss_flags!=SS_AUTODISARM)failed=1;
	if(sigaltstack(&off,NULL)<0||sigaltstack(&old,NULL)<0)failed=1;
	sigaction(SIGUSR1,&previous,NULL);
	__coro_stack_destroy(&stack);
	printf("coro altstack: %s\n",failed?"FAIL":"PASS");
	return failed;
}

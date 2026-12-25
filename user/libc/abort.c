#include<defines.h>
#include<signal.h>
#include<stdint.h>
#include<stdio.h>
#include<stdbool.h>
#include<string.h>
#include<unistd.h>
#include<pthread.h>
#include"libc.h"

// sent to this thread, so that its handler has run, on it, when the call returns
__attribute__((no_stack_protector)) static void raise_abort(void){
	sigset_t set;
	pthread_t self=pthread_self();
	sigemptyset(&set);
	sigaddset(&set,SIGABRT);
	(void)sigprocmask(SIG_UNBLOCK,&set,NULL);
	if(self)(void)pthread_kill(self,SIGABRT);
	else (void)raise(SIGABRT);
}

// a handler that returns, or an ignored SIGABRT, does not keep the process alive
__attribute__((no_stack_protector)) weak_func noreturn void abort(void){
	static int early;
	int*entered=__pthread_abort_flag();
	if(!entered)entered=&early;
	// a handler that calls abort() again goes straight to the default action
	if(!__atomic_exchange_n(entered,1,__ATOMIC_SEQ_CST))raise_abort();
	struct sigaction action={.sa_handler=SIG_DFL};
	(void)sigaction(SIGABRT,&action,NULL);
	raise_abort();
	_exit(128+SIGABRT);
}

weak_func void __assert_fail(const char*expr,const char*file,int line,const char*func){
	static bool in_assert=false;
	if(in_assert)abort();
	in_assert=true;
	printf("assert(%s) failed at %s@%s:%d\n",expr,file,func,line);
	abort();
}

void*__stack_chk_guard cdecl_attr_used cdecl_attr_externally_visible;

/*
 * Give the guard its value from the random bytes the kernel passed, keeping a
 * zero first byte so that a string read cannot run into it. Changing it under
 * a protected frame would fail that frame's check, hence the early callers.
 */
__attribute__((no_stack_protector)) void __libc_stack_guard_init(const void*random){
	uintptr_t value;
	if(!random)return;
	memcpy(&value,random,sizeof(value));
	__stack_chk_guard=(void*)(value&~(uintptr_t)0xff);
}

__attribute__((no_stack_protector))
weak_func cdecl_attr_used cdecl_attr_externally_visible noreturn void __stack_chk_fail(void){
	// the stack is not to be trusted: no formatted output, no buffers
	static const char message[]="stack smashing detected\n";
	(void)!write(STDERR_FILENO,message,sizeof(message)-1);
	abort();
}

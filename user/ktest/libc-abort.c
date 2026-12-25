/* SPDX-License-Identifier: LGPL-3.0-or-later */
// the stack protector's value, and that abort() always ends the process
#include<pthread.h>
#include<setjmp.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/auxv.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);
extern void*__stack_chk_guard;

static uintptr_t early_guard;

// ld.so runs this before main: the guard has to be there already
__attribute__((constructor))static void read_early_guard(void){
	early_guard=(uintptr_t)__stack_chk_guard;
}

// what a protected function calls on finding its guard changed; tests are built without protection
extern void __stack_chk_fail(void);
// writes past a local array, in a file built with protection
extern void libc_smash_stack(size_t length);

static void ignore_abort(int sig){
	(void)sig;
}

static void abort_again(int sig){
	(void)sig;
	abort();
}

// both threads arrive before either aborts
static void*abort_thread(void*arg){
	unsigned*arrived=arg;
	__atomic_add_fetch(arrived,1,__ATOMIC_SEQ_CST);
	while(__atomic_load_n(arrived,__ATOMIC_SEQ_CST)<2);
	abort();
}

static jmp_buf out;
static pthread_t jumper;

// a handler that leaves abort() for good, on the thread that set the target
static void jump_out(int sig){
	(void)sig;
	if(pthread_self()==jumper)longjmp(out,1);
}

static void*abort_here(void*arg){
	(void)arg;
	abort();
}

enum ending{OVERRUN,SMASH,PLAIN,BLOCKED,IGNORED,HANDLED,REENTERED,TOGETHER,ESCAPED};

// whether a child that ends in that way is killed by SIGABRT within a few seconds
static bool aborts(enum ending ending){
	int status=0;
	pid_t pid=fork(),got=0;
	if(!pid){
		sigset_t set;
		sigemptyset(&set),sigaddset(&set,SIGABRT);
		if(ending==BLOCKED)sigprocmask(SIG_BLOCK,&set,NULL);
		if(ending==IGNORED)signal(SIGABRT,SIG_IGN);
		if(ending==HANDLED)signal(SIGABRT,ignore_abort);
		if(ending==REENTERED)signal(SIGABRT,abort_again);
		if(ending==TOGETHER){
			static unsigned arrived;
			pthread_t other;
			signal(SIGABRT,ignore_abort);
			if(pthread_create(&other,NULL,abort_thread,&arrived))_exit(1);
			abort_thread(&arrived);
		}
		if(ending==ESCAPED){
			pthread_t other;
			jumper=pthread_self();
			signal(SIGABRT,jump_out);
			if(!setjmp(out))abort();
			if(pthread_create(&other,NULL,abort_here,NULL))_exit(1);
			pthread_join(other,NULL);
			_exit(0);
		}
		volatile size_t length=48;
		if(ending==OVERRUN)libc_smash_stack(length);
		else if(ending==SMASH)__stack_chk_fail();
		else abort();
		_exit(0);
	}
	if(pid<0)return false;
	for(unsigned i=0;i<500&&!(got=waitpid(pid,&status,WNOHANG));i++)usleep(10000);
	if(!got){
		kill(pid,SIGKILL);
		waitpid(pid,&status,0);
		return false;
	}
	return got==pid&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGABRT;
}

void test_libc_abort(void){
	const void*random=(const void*)getauxval(AT_RANDOM);
	uintptr_t expected=0;
	if(random)memcpy(&expected,random,sizeof(expected));
	expected&=~(uintptr_t)0xff;
	ktest_check(expected&&(uintptr_t)__stack_chk_guard==expected,
		"libc: the stack guard comes from AT_RANDOM with a zero low byte");
	ktest_check(early_guard&&early_guard==(uintptr_t)__stack_chk_guard,
		"libc: the stack guard is set before constructors run");
	ktest_check(aborts(OVERRUN),"libc: writing past a local array is caught and ends the process");
	ktest_check(aborts(SMASH),"libc: a detected stack smash ends the process with SIGABRT");
	ktest_check(aborts(PLAIN),"libc: abort ends the process");
	ktest_check(aborts(BLOCKED),"libc: abort ends a process that blocks SIGABRT");
	ktest_check(aborts(IGNORED),"libc: abort ends a process that ignores SIGABRT");
	ktest_check(aborts(HANDLED),"libc: abort ends a process whose handler returns");
	ktest_check(aborts(REENTERED),"libc: abort from a SIGABRT handler ends the process with SIGABRT");
	bool together=true;
	for(unsigned i=0;i<20;i++)together=together&&aborts(TOGETHER);
	ktest_check(together,"libc: two threads aborting at once end the process with SIGABRT");
	ktest_check(aborts(ESCAPED),"libc: abort still ends the process after a handler jumped out of one");
}

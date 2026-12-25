/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A call with a time that a signal interrupted ends when it would have, or says how much was left. */
#include<errno.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/syscall.h>
#include<sys/wait.h>
#include"restart.h"

extern void ktest_check(bool ok,const char*what);

#define WHOLE_MS 2500
#define PART_US 600000
#define NSEC_PER_MSEC 1000000

enum timed{
	// the time left goes where the time asked for was
	TIMED_NANOSLEEP,
	TIMED_PPOLL,
	TIMED_PSELECT,
	TIMED_CLOCK,
	TIMED_FUTEX,
	TIMED_CLOCK_ABSOLUTE,
	TIMED_FUTEX_ABSOLUTE,
	// has nowhere to put the time left
	TIMED_FAULT,
	TIMED_COUNT,
};

enum interruption{
	// stopped and continued, twice
	INTERRUPT_STOP,
	// the same, and then a handler with SA_RESTART
	INTERRUPT_HANDLER,
	// the handler is due as soon as the process is continued
	INTERRUPT_BOTH,
};

static restart_shared*shared;

static int64_t now_ms(void){
	struct timespec now={0};
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (int64_t)now.tv_sec*1000+now.tv_nsec/NSEC_PER_MSEC;
}

static void timed_call(enum timed call){
	bool absolute=call==TIMED_CLOCK_ABSOLUTE||call==TIMED_FUTEX_ABSOLUTE;
	struct timespec left={0};
	int64_t ms=WHOLE_MS;
	shared->started=now_ms();
	if(absolute)ms+=shared->started;
	struct timespec whole={.tv_sec=ms/1000,.tv_nsec=ms%1000*NSEC_PER_MSEC};
	// the one of futex is of words
	long words[2]={(long)whole.tv_sec,(long)whole.tv_nsec};
	shared->ready=1;
	switch(call){
		case TIMED_NANOSLEEP:
			shared->result=syscall(SYS_nanosleep,&whole,&whole);
			left=whole;
			break;
		case TIMED_PPOLL:
			shared->result=syscall(NR_ppoll,NULL,0,&whole,NULL,0);
			left=whole;
			break;
		case TIMED_PSELECT:
			shared->result=syscall(NR_pselect6,0,NULL,NULL,NULL,&whole,NULL);
			left=whole;
			break;
		case TIMED_CLOCK:
			shared->result=syscall(SYS_clock_nanosleep,CLOCK_MONOTONIC,0,&whole,&left);
			break;
		case TIMED_FUTEX:
			shared->result=syscall(SYS_futex,&shared->word,FUTEX_WAIT,0,words,NULL,0);
			break;
		case TIMED_CLOCK_ABSOLUTE:
			shared->result=syscall(SYS_clock_nanosleep,CLOCK_MONOTONIC,TIMER_ABSTIME,&whole,NULL);
			break;
		case TIMED_FUTEX_ABSOLUTE:
			shared->result=syscall(SYS_futex,&shared->word,FUTEX_WAIT_BITSET,0,words,NULL,UINT32_MAX);
			break;
		default:
			shared->result=syscall(SYS_nanosleep,&whole,(uintptr_t)8);
			break;
	}
	shared->ended=now_ms();
	shared->left=(int64_t)left.tv_sec*1000+left.tv_nsec/NSEC_PER_MSEC;
	// nothing goes on from here, neither what was interrupted nor what ended
	shared->again=syscall(SYS_restart_syscall);
}

static bool timed_interrupt(enum timed call,enum interruption how){
	int status=0;
	int64_t begun,last=0;
	pid_t pid;
	bool good;
	memset(shared,0,sizeof(*shared));
	if(!(pid=fork())){
		restart_catch(shared,SIGUSR1,SA_RESTART);
		timed_call(call);
		_exit(0);
	}
	good=pid>0&&restart_reaches(&shared->ready,1)&&restart_settles(pid);
	begun=now_ms();
	for(unsigned i=0;good&&call!=TIMED_FAULT&&i<2;i++){
		usleep(PART_US);
		last=now_ms();
		// what is sent to a stopped process waits for it to be continued
		if(how==INTERRUPT_BOTH&&i==1)good=!kill(pid,SIGSTOP)&&waitpid(pid,&status,WUNTRACED)==pid&&
			WIFSTOPPED(status)&&!kill(pid,SIGUSR1)&&!kill(pid,SIGCONT);
		else good=restart_stop_continue(pid)&&restart_settles(pid);
	}
	if(good&&call==TIMED_FAULT)good=restart_stop_continue(pid);
	if(good&&how==INTERRUPT_HANDLER)last=now_ms(),good=!kill(pid,SIGUSR1);
	if(pid>0){
		if(!good)kill(pid,SIGKILL);
		while(waitpid(pid,&status,0)<0&&errno==EINTR);
	}
	if(!good||!WIFEXITED(status)||WEXITSTATUS(status)||shared->again!=-EINTR)return false;
	if(call==TIMED_FAULT)return shared->result==-EFAULT&&shared->ended-shared->started<WHOLE_MS;
	if(how!=INTERRUPT_STOP){
		if(shared->result!=-EINTR||shared->handled!=1)return false;
		if(call>TIMED_CLOCK)return true;
		// these take up what was left when they were interrupted, whatever time went by until they went on
		if(call!=TIMED_NANOSLEEP&&call!=TIMED_CLOCK)return shared->left>0&&shared->left<=WHOLE_MS-PART_US/1000;
		// it had begun by then, so no more than this was left, give or take one of the clock
		return shared->left>0&&shared->left<=begun+WHOLE_MS-last+1;
	}
	if(shared->result!=(call==TIMED_FUTEX||call==TIMED_FUTEX_ABSOLUTE?-ETIMEDOUT:0))return false;
	// had it begun anew it would have ended that long after it was last continued
	return shared->ended-shared->started>=WHOLE_MS-1&&shared->ended<last+WHOLE_MS;
}

void test_restart_timed(void){
	static const char*const names[TIMED_COUNT]={
		"nanosleep","timed ppoll","timed pselect6","clock_nanosleep","timed futex wait","absolute clock_nanosleep","absolute futex wait",
	};
	char what[112];
	if(!(shared=restart_shared_new())){
		ktest_check(false,"map the memory shared with the interrupted process");
		return;
	}
	for(enum timed call=0;call<TIMED_FAULT;call++){
		snprintf(what,sizeof(what),"%s ends in time though stopped and continued",names[call]);
		ktest_check(timed_interrupt(call,INTERRUPT_STOP),what);
		snprintf(what,sizeof(what),"%s fails with EINTR after a handler with SA_RESTART",names[call]);
		ktest_check(timed_interrupt(call,INTERRUPT_HANDLER),what);
		snprintf(what,sizeof(what),"%s fails with EINTR if continued into a handler",names[call]);
		ktest_check(timed_interrupt(call,INTERRUPT_BOTH),what);
	}
	ktest_check(timed_interrupt(TIMED_FAULT,INTERRUPT_STOP),"nanosleep fails with EFAULT if the time left cannot be stored");
	ktest_check(syscall(SYS_restart_syscall)==-EINTR,"restart_syscall fails with EINTR when nothing was interrupted");
	munmap(shared,sizeof(*shared));
}

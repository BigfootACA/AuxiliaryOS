/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Waiting for descriptors or a signal goes on after a stop, but any handler ends it. */
#include<errno.h>
#include<poll.h>
#include<signal.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/auxv.h>
#include<sys/mman.h>
#include<sys/syscall.h>
#include<sys/wait.h>
#include"restart.h"

extern void ktest_check(bool ok,const char*what);

// far more than a call here waits
#define LONG_SECONDS 60

enum poll_call{
	POLL_PPOLL,
	POLL_PPOLL_TIMEOUT,
	POLL_PSELECT,
	POLL_PSELECT_TIMEOUT,
	POLL_COUNT,
	// has a time it cannot store the rest of
	POLL_PPOLL_READONLY=POLL_COUNT,
	POLL_PSELECT_READONLY,
};

static restart_shared*shared;

static bool is_select(int call){
	return call==POLL_PSELECT||call==POLL_PSELECT_TIMEOUT||call==POLL_PSELECT_READONLY;
}

static bool case_open(restart_case*c){
	int fds[2];
	if(pipe(fds))return false;
	c->fd=fds[0],c->other=fds[1];
	return true;
}

// 0 once the pipe has something to read
static long case_call(const restart_case*c){
	size_t page=getauxval(AT_PAGESZ);
	struct pollfd item={.fd=c->fd,.events=POLLIN};
	unsigned long set[1024/(8*sizeof(unsigned long))]={0};
	unsigned bits=8*sizeof(*set),at=(unsigned)c->fd/bits;
	unsigned long bit=1UL<<((unsigned)c->fd%bits);
	bool timed=c->call!=POLL_PPOLL&&c->call!=POLL_PSELECT;
	struct timespec*whole=mmap(NULL,page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	long r;
	if(whole==MAP_FAILED)return -ENOMEM;
	whole->tv_sec=LONG_SECONDS;
	if(c->call>=POLL_COUNT&&mprotect(whole,page,PROT_READ))return -errno;
	set[at]=bit;
	shared->ready=1;
	if(is_select(c->call))r=syscall(NR_pselect6,c->fd+1,set,NULL,NULL,timed?whole:NULL,NULL);
	else r=syscall(NR_ppoll,&item,1,timed?whole:NULL,NULL,0);
	if(r<0)return r;
	return r==1&&(is_select(c->call)?set[at]==bit:item.revents==POLLIN)?0:-EIO;
}

static bool case_release(const restart_case*c){
	return write(c->other,"",1)==1;
}

/*
 * A process waits for a signal it otherwise blocks: stops do not end that, the
 * handler does, and then the signal is blocked again.
 */
static bool suspend_interrupt(void){
	int status=0;
	pid_t pid;
	bool good=true;
	memset(shared,0,offsetof(restart_shared,fill));
	if(!(pid=fork())){
		sigset_t blocked,none,now;
		sigemptyset(&none);
		sigemptyset(&blocked);
		sigaddset(&blocked,SIGUSR1);
		sigprocmask(SIG_SETMASK,&blocked,NULL);
		restart_catch(shared,SIGUSR1,SA_RESTART);
		shared->ready=1;
		shared->result=sigsuspend(&none)<0?-errno:0;
		if(sigprocmask(SIG_SETMASK,NULL,&now)||!sigismember(&now,SIGUSR1))_exit(1);
		_exit(0);
	}
	good=pid>0&&restart_reaches(&shared->ready,1)&&restart_settles(pid);
	for(unsigned i=0;good&&i<3;i++)good=restart_stop_continue(pid)&&restart_settles(pid)&&restart_state(pid)=='S'&&!shared->handled;
	if(good)good=!kill(pid,SIGUSR1);
	if(pid>0){
		if(!good)kill(pid,SIGKILL);
		while(waitpid(pid,&status,0)<0&&errno==EINTR);
	}
	return good&&WIFEXITED(status)&&!WEXITSTATUS(status)&&shared->result==-EINTR&&shared->handled==1;
}

void test_restart_poll(void){
	static const restart_ops ops={.open=case_open,.call=case_call,.release=case_release};
	static const char*const names[]={
		"ppoll","ppoll with a time","pselect6","pselect6 with a time",
		"ppoll with a time in read-only memory","pselect6 with a time in read-only memory",
	};
	char what[128];
	if(!(shared=restart_shared_new())){
		ktest_check(false,"map the memory shared with the interrupted process");
		return;
	}
	for(int call=0;call<POLL_COUNT;call++){
		snprintf(what,sizeof(what),"%s goes on after the process was stopped and continued",names[call]);
		ktest_check(restart_interrupt(shared,&ops,call,false,0)==0,what);
		snprintf(what,sizeof(what),"%s fails with EINTR after a handler with SA_RESTART",names[call]);
		ktest_check(restart_interrupt(shared,&ops,call,true,SA_RESTART)==-EINTR,what);
	}
	for(int call=POLL_PPOLL_READONLY;call<=POLL_PSELECT_READONLY;call++){
		restart_case c={.call=call,.fd=-1,.other=-1};
		snprintf(what,sizeof(what),"%s fails with EINTR after the process was stopped and continued",names[call]);
		ktest_check(restart_interrupt(shared,&ops,call,false,0)==-EINTR,what);
		snprintf(what,sizeof(what),"%s reports what is ready",names[call]);
		ktest_check(case_open(&c)&&case_release(&c)&&!case_call(&c),what);
		if(c.fd>=0)close(c.fd),close(c.other);
	}
	ktest_check(suspend_interrupt(),"sigsuspend waits on after the process was stopped and continued, until a handler ran");
	munmap(shared,sizeof(*shared));
}

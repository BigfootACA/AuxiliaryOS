/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Whether waiting for a file or for a lock on one goes on after a signal, or fails with EINTR. */
#include<errno.h>
#include<fcntl.h>
#include<pty.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<termios.h>
#include<unistd.h>
#include<sys/eventfd.h>
#include<sys/file.h>
#include<sys/mman.h>
#include<sys/signalfd.h>
#include<sys/syscall.h>
#include<sys/timerfd.h>
#include<sys/wait.h>
#include"restart.h"

extern void ktest_check(bool ok,const char*what);

#define ROUNDS 3
#define LINE "line\n"

enum file_call{
	FILE_EVENTFD_READ,
	FILE_EVENTFD_WRITE,
	FILE_SIGNALFD_READ,
	FILE_TIMERFD_READ,
	FILE_MASTER_READ,
	FILE_SLAVE_READ,
	FILE_SLAVE_WRITE,
	FILE_FLOCK,
	FILE_SETLKW,
	FILE_OFD_SETLKW,
	FILE_COUNT,
};

typedef struct file_case{
	enum file_call call;
	// the one the call is on, and the one it is let go on by
	int fd,other;
	pid_t pid;
}file_case;

static restart_shared*shared;

static long lock_set(int fd,int command,short type){
	struct flock lock={.l_type=type,.l_whence=SEEK_SET,.l_start=0,.l_len=1};
	return syscall(SYS_fcntl,fd,command,&lock);
}

static bool case_open(file_case*c){
	char path[]="/tmp/ktest-restart-XXXXXX";
	char data[256]={0};
	struct termios mode;
	sigset_t set;
	c->fd=c->other=-1;
	switch(c->call){
		case FILE_EVENTFD_READ:
			return (c->fd=eventfd(0,0))>=0;
		case FILE_EVENTFD_WRITE:
			return (c->fd=eventfd(0,0))>=0&&!eventfd_write(c->fd,UINT64_MAX-1);
		case FILE_SIGNALFD_READ:
			sigemptyset(&set);
			sigaddset(&set,SIGUSR2);
			return (c->fd=signalfd(-1,&set,0))>=0;
		case FILE_TIMERFD_READ:
			return (c->fd=timerfd_create(CLOCK_MONOTONIC,0))>=0;
		case FILE_MASTER_READ:
			return !openpty(&c->fd,&c->other,NULL,NULL,NULL);
		case FILE_SLAVE_READ:
			return !openpty(&c->other,&c->fd,NULL,NULL,NULL);
		case FILE_SLAVE_WRITE:
			if(openpty(&c->other,&c->fd,NULL,NULL,NULL)||tcgetattr(c->fd,&mode))return false;
			fcntl(c->fd,F_SETFL,O_RDWR|O_NONBLOCK);
			while(write(c->fd,data,sizeof(data))>0);
			return errno==EAGAIN&&!fcntl(c->fd,F_SETFL,O_RDWR);
		default:
			if((c->other=mkstemp(path))<0)return false;
			c->fd=open(path,O_RDWR);
			unlink(path);
			if(c->fd<0)return false;
			if(c->call==FILE_FLOCK)return !flock(c->other,LOCK_EX);
			return !lock_set(c->other,c->call==FILE_SETLKW?F_SETLK:F_OFD_SETLK,F_WRLCK);
	}
}

// 0 once what it waited for came
static long case_call(const file_case*c){
	char data[sizeof(struct signalfd_siginfo)];
	uint64_t value=1;
	sigset_t set;
	long r;
	switch(c->call){
		case FILE_SIGNALFD_READ:
			sigemptyset(&set);
			sigaddset(&set,SIGUSR2);
			sigprocmask(SIG_BLOCK,&set,NULL);
			shared->ready=1;
			r=syscall(SYS_read,c->fd,data,sizeof(data));
			return r==(long)sizeof(data)?0:r;
		case FILE_EVENTFD_READ:
		case FILE_TIMERFD_READ:
			shared->ready=1;
			r=syscall(SYS_read,c->fd,&value,sizeof(value));
			return r==(long)sizeof(value)?0:r;
		case FILE_EVENTFD_WRITE:
			shared->ready=1;
			r=syscall(SYS_write,c->fd,&value,sizeof(value));
			return r==(long)sizeof(value)?0:r;
		case FILE_MASTER_READ:
		case FILE_SLAVE_READ:
			shared->ready=1;
			r=syscall(SYS_read,c->fd,data,sizeof(data));
			return r>0&&!memcmp(data,"line",4)?0:r;
		case FILE_SLAVE_WRITE:
			shared->ready=1;
			r=syscall(SYS_write,c->fd,LINE,strlen(LINE));
			return r==(long)strlen(LINE)?0:r;
		case FILE_FLOCK:
			shared->ready=1;
			return syscall(SYS_flock,c->fd,LOCK_EX);
		default:
			shared->ready=1;
			return lock_set(c->fd,c->call==FILE_SETLKW?F_SETLKW:F_OFD_SETLKW,F_WRLCK);
	}
}

static bool case_release(const file_case*c){
	struct itimerspec now={.it_value={.tv_nsec=1}};
	char data[1024];
	uint64_t value;
	switch(c->call){
		case FILE_EVENTFD_READ:return !eventfd_write(c->fd,1);
		case FILE_EVENTFD_WRITE:return read(c->fd,&value,sizeof(value))==(ssize_t)sizeof(value);
		case FILE_SIGNALFD_READ:return !kill(c->pid,SIGUSR2);
		case FILE_TIMERFD_READ:return !timerfd_settime(c->fd,0,&now,NULL);
		case FILE_MASTER_READ:
		case FILE_SLAVE_READ:return write(c->other,LINE,strlen(LINE))==(ssize_t)strlen(LINE);
		case FILE_SLAVE_WRITE:return read(c->other,data,sizeof(data))>0;
		case FILE_FLOCK:return !flock(c->other,LOCK_UN);
		default:return !lock_set(c->other,c->call==FILE_SETLKW?F_SETLK:F_OFD_SETLK,F_UNLCK);
	}
}

// what the call returned after ROUNDS signals to a handler with those flags or, without one, stops
static long case_interrupt(enum file_call call,bool handler,int flags){
	file_case c={.call=call};
	int status=0;
	bool good=case_open(&c);
	memset(shared,0,offsetof(restart_shared,fill));
	if(!(c.pid=fork())){
		if(handler)restart_catch(shared,SIGUSR1,flags);
		shared->result=case_call(&c);
		_exit(0);
	}
	good=good&&c.pid>0&&restart_reaches(&shared->ready,1)&&restart_settles(c.pid)&&restart_state(c.pid)=='S';
	for(unsigned i=0;good&&i<ROUNDS&&restart_state(c.pid)!='Z';i++){
		good=handler?!kill(c.pid,SIGUSR1)&&restart_reaches(&shared->handled,i+1):restart_stop_continue(c.pid);
		good=good&&restart_settles(c.pid);
	}
	if(good&&restart_state(c.pid)!='Z')good=case_release(&c);
	if(c.pid>0){
		// what was let go on is to end, which it need not have by now
		for(unsigned i=0;good&&i<5000&&restart_state(c.pid)!='Z';i++)usleep(1000);
		if(restart_state(c.pid)!='Z')good=false,kill(c.pid,SIGKILL);
		while(waitpid(c.pid,&status,0)<0&&errno==EINTR);
	}
	if(c.fd>=0)close(c.fd);
	if(c.other>=0)close(c.other);
	return good&&WIFEXITED(status)&&!WEXITSTATUS(status)?shared->result:-ECHILD;
}

void test_restart_file(void){
	static const char*const names[FILE_COUNT]={
		"eventfd read","eventfd write","signalfd read","timerfd read","pty master read","pty slave read","pty slave write",
		"flock","F_SETLKW","F_OFD_SETLKW",
	};
	char what[112];
	if(!(shared=restart_shared_new())){
		ktest_check(false,"map the memory shared with the interrupted process");
		return;
	}
	for(enum file_call call=0;call<FILE_COUNT;call++){
		snprintf(what,sizeof(what),"%s goes on after the process was stopped and continued",names[call]);
		ktest_check(case_interrupt(call,false,0)==0,what);
		snprintf(what,sizeof(what),"%s goes on after a handler with SA_RESTART",names[call]);
		ktest_check(case_interrupt(call,true,SA_RESTART)==0,what);
		snprintf(what,sizeof(what),"%s fails with EINTR after a handler without SA_RESTART",names[call]);
		ktest_check(case_interrupt(call,true,0)==-EINTR,what);
	}
	munmap(shared,sizeof(*shared));
}

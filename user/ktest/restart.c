/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Whether a system call that a signal interrupted is made again, or fails with EINTR. */
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/syscall.h>
#include<sys/wait.h>
#include"restart.h"

extern void ktest_check(bool ok,const char*what);

#define DATA "data"
#define DATA_SIZE 4
#define CHILD_CODE 7
#define ROUNDS 3
#define LIMIT 5000
#define POSITION_USERS 4
#define POSITION_SIGNALS 4000
#define POSITION_SIZE (1U<<16)

enum call{
	CALL_READ,
	CALL_WRITE,
	CALL_WAIT4,
	CALL_WAITID,
	CALL_FUTEX,
	CALL_COUNT,
};

enum outcome{
	CALL_DONE,
	CALL_EINTR,
	CALL_OTHER,
};

static restart_shared*shared,*counted;

restart_shared*restart_shared_new(void){
	restart_shared*map=mmap(NULL,sizeof(*map),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
	return map==MAP_FAILED?NULL:map;
}

static void restart_handler(int sig){
	(void)sig;
	counted->handled++;
}

void restart_catch(restart_shared*map,int sig,int flags){
	struct sigaction action={.sa_handler=restart_handler,.sa_flags=flags};
	counted=map;
	sigemptyset(&action.sa_mask);
	sigaction(sig,&action,NULL);
}

char restart_state(pid_t pid){
	char path[40],text[256],*end;
	ssize_t n;
	int fd;
	snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid);
	if((fd=open(path,O_RDONLY))<0)return 0;
	n=read(fd,text,sizeof(text)-1);
	close(fd);
	if(n<=0)return 0;
	text[n]=0;
	return (end=strrchr(text,')'))&&end[1]?end[2]:0;
}

bool restart_settles(pid_t pid){
	for(unsigned i=0;i<LIMIT;i++){
		char state=restart_state(pid);
		if(state=='S'||state=='Z')return true;
		usleep(1000);
	}
	return false;
}

bool restart_reaches(volatile unsigned*value,unsigned want){
	for(unsigned i=0;i<LIMIT&&*value<want;i++)usleep(1000);
	return *value>=want;
}

// syscall() returns the error itself
static enum outcome outcome_of(bool done,long result){
	return done?CALL_DONE:result==-EINTR?CALL_EINTR:CALL_OTHER;
}

// makes the call, which blocks until the other side of the pipe acts
static enum outcome call_make(enum call call,int*to,int*from){
	char data[DATA_SIZE]={0};
	int status=0;
	pid_t child=0;
	siginfo_t info={0};
	long r;
	if(call==CALL_WAIT4||call==CALL_WAITID){
		if(!(child=fork()))_exit(read(to[0],data,DATA_SIZE)==DATA_SIZE?CHILD_CODE:1);
		if(child<0)return CALL_OTHER;
	}
	shared->ready=1;
	switch(call){
		case CALL_READ:
			r=syscall(SYS_read,to[0],data,DATA_SIZE);
			return outcome_of(r==DATA_SIZE&&!memcmp(data,DATA,DATA_SIZE),r);
		case CALL_WRITE:
			r=syscall(SYS_write,from[1],DATA,DATA_SIZE);
			return outcome_of(r==DATA_SIZE,r);
		case CALL_WAIT4:
			r=syscall(SYS_wait4,child,&status,0,NULL);
			return outcome_of(r==child&&WIFEXITED(status)&&WEXITSTATUS(status)==CHILD_CODE,r);
		case CALL_WAITID:
			r=syscall(SYS_waitid,P_PID,child,&info,WEXITED,NULL);
			return outcome_of(!r&&info.si_pid==child&&info.si_status==CHILD_CODE,r);
		case CALL_FUTEX:
			r=syscall(SYS_futex,&shared->word,FUTEX_WAIT,0,NULL,NULL,0);
			return outcome_of(!r,r);
		default:return CALL_OTHER;
	}
}

// lets the call go on, if it still waits
static bool call_release(enum call call,int*to,int*from){
	char data[1024];
	if(call==CALL_FUTEX)return syscall(SYS_futex,&shared->word,FUTEX_WAKE,1,NULL,NULL,0)>=0;
	if(call!=CALL_WRITE)return write(to[1],DATA,DATA_SIZE)==DATA_SIZE;
	return read(from[0],data,sizeof(data))==(ssize_t)sizeof(data);
}

static bool pipe_fill(int fd){
	char data[1024]={0};
	int flags=fcntl(fd,F_GETFL);
	if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK))return false;
	while(write(fd,data,sizeof(data))>0);
	return errno==EAGAIN&&!fcntl(fd,F_SETFL,flags);
}

bool restart_stop_continue(pid_t pid){
	int status;
	return !kill(pid,SIGSTOP)&&waitpid(pid,&status,WUNTRACED)==pid&&WIFSTOPPED(status)&&!kill(pid,SIGCONT);
}

/*
 * What becomes of a call interrupted ROUNDS times, by a handler with those
 * flags or, without one, by being stopped and continued.
 */
static enum outcome call_interrupt(enum call call,bool handler,int flags){
	int to[2],from[2],status=0;
	bool good=true;
	pid_t pid;
	memset(shared,0,sizeof(*shared));
	if(pipe(to))return CALL_OTHER;
	if(pipe(from)){
		close(to[0]),close(to[1]);
		return CALL_OTHER;
	}
	if(call==CALL_WRITE)good=pipe_fill(from[1]);
	if(!(pid=fork())){
		if(handler)restart_catch(shared,SIGUSR1,flags);
		_exit(call_make(call,to,from));
	}
	good=good&&pid>0&&restart_reaches(&shared->ready,1)&&restart_settles(pid);
	for(unsigned i=0;good&&i<ROUNDS;i++){
		if(restart_state(pid)=='Z')break;
		good=handler?!kill(pid,SIGUSR1)&&restart_reaches(&shared->handled,i+1):restart_stop_continue(pid);
		good=good&&restart_settles(pid);
	}
	if(!call_release(call,to,from))good=false;
	if(pid>0){
		if(!restart_settles(pid)||!good)kill(pid,SIGKILL);
		while(waitpid(pid,&status,0)<0&&errno==EINTR);
	}
	close(to[0]),close(to[1]),close(from[0]),close(from[1]);
	return good&&WIFEXITED(status)?(enum outcome)WEXITSTATUS(status):CALL_OTHER;
}

// two signals at once: the handler entered first decides, and the other one changes nothing
static enum outcome call_interrupt_both(int first,int second){
	int to[2],status=0;
	bool good;
	pid_t pid;
	memset(shared,0,sizeof(*shared));
	if(pipe(to))return CALL_OTHER;
	if(!(pid=fork())){
		restart_catch(shared,SIGUSR1,first);
		restart_catch(shared,SIGUSR2,second);
		_exit(call_make(CALL_READ,to,to));
	}
	good=pid>0&&restart_reaches(&shared->ready,1)&&restart_settles(pid)&&!kill(pid,SIGSTOP)&&
		waitpid(pid,&status,WUNTRACED)==pid&&WIFSTOPPED(status)&&
		!kill(pid,SIGUSR1)&&!kill(pid,SIGUSR2)&&!kill(pid,SIGCONT)&&
		restart_reaches(&shared->handled,2)&&restart_settles(pid);
	if(write(to[1],DATA,DATA_SIZE)!=DATA_SIZE)good=false;
	if(pid>0){
		if(!good)kill(pid,SIGKILL);
		while(waitpid(pid,&status,0)<0&&errno==EINTR);
	}
	close(to[0]),close(to[1]);
	return good&&WIFEXITED(status)?(enum outcome)WEXITSTATUS(status):CALL_OTHER;
}

// a write that has some of its data taken says how much, whatever the handler asked for
static bool write_partial(void){
	int to[2],status=0;
	bool good;
	pid_t pid;
	memset(shared,0,sizeof(*shared));
	if(pipe(to))return false;
	if(!(pid=fork())){
		restart_catch(shared,SIGUSR1,SA_RESTART);
		shared->ready=1;
		long n=syscall(SYS_write,to[1],shared->fill,RESTART_FILL_SIZE);
		_exit(!(n>0&&n<(long)RESTART_FILL_SIZE));
	}
	good=pid>0&&restart_reaches(&shared->ready,1)&&restart_settles(pid)&&
		!kill(pid,SIGUSR1)&&restart_reaches(&shared->handled,1)&&restart_settles(pid)&&restart_state(pid)=='Z';
	if(pid>0){
		if(!good)kill(pid,SIGKILL);
		while(waitpid(pid,&status,0)<0&&errno==EINTR);
	}
	close(to[0]),close(to[1]);
	return good&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

// one of several that share a position, with signals coming all the time; 0 if none of its calls failed
static int position_use(int fd,char*data){
	// the seconds and microseconds between signals, and before the first
	long every[4]={0,300,0,300};
	restart_catch(shared,SIGALRM,0);
	if(syscall(SYS_setitimer,0,every,NULL))return 4;
	while(shared->handled<POSITION_SIGNALS){
		if(syscall(SYS_lseek,fd,0,SEEK_SET)<0)return 1;
		if(syscall(SYS_read,fd,data,POSITION_SIZE)<0)return 2;
		if(syscall(SYS_lseek,fd,0,SEEK_SET)<0)return 1;
		if(syscall(SYS_write,fd,data,POSITION_SIZE)<0)return 3;
	}
	return 0;
}

// waiting for another to be done with the position of a file is not for a signal to end
static bool position_shared(void){
	char path[]="/tmp/ktest-position-XXXXXX";
	pid_t pids[POSITION_USERS];
	int fd=mkstemp(path),status;
	bool good=fd>=0;
	if(!good)return false;
	unlink(path);
	memset(shared,0,sizeof(*shared));
	for(unsigned i=0;i<POSITION_USERS;i++)if(!(pids[i]=fork()))_exit(position_use(fd,shared->fill));
	for(unsigned i=0;i<POSITION_USERS;i++){
		if(pids[i]<0){
			good=false;
			continue;
		}
		while(waitpid(pids[i],&status,0)<0&&errno==EINTR);
		good=WIFEXITED(status)&&!WEXITSTATUS(status)&&good;
	}
	close(fd);
	return good;
}

void test_restart(void){
	static const char*const names[CALL_COUNT]={"pipe read","pipe write","wait4","waitid","futex wait"};
	char what[96];
	if(!(shared=restart_shared_new())){
		ktest_check(false,"map the memory shared with the interrupted process");
		return;
	}
	for(enum call call=0;call<CALL_COUNT;call++){
		snprintf(what,sizeof(what),"a %s goes on after the process was stopped and continued",names[call]);
		ktest_check(call_interrupt(call,false,0)==CALL_DONE,what);
		snprintf(what,sizeof(what),"a %s goes on after a handler with SA_RESTART",names[call]);
		ktest_check(call_interrupt(call,true,SA_RESTART)==CALL_DONE,what);
		snprintf(what,sizeof(what),"a %s fails with EINTR after a handler without SA_RESTART",names[call]);
		ktest_check(call_interrupt(call,true,0)==CALL_EINTR,what);
	}
	ktest_check(call_interrupt_both(SA_RESTART,0)==CALL_DONE,"the first of two handlers has the read made again");
	ktest_check(call_interrupt_both(0,SA_RESTART)==CALL_EINTR,"the first of two handlers has the read fail");
	ktest_check(write_partial(),"a write cut short returns what it wrote, with SA_RESTART too");
	ktest_check(position_shared(),"a signal does not end the wait for the position of a file");
	munmap(shared,sizeof(*shared));
}

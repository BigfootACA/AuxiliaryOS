/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Threads and the end of their process: a fatal signal, like exit_group,
 * ends every thread of the process, and wait reports the process only once
 * none of them runs any more.
 */
#include<fcntl.h>
#include<pthread.h>
#include<signal.h>
#include<stdio.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<syscall.h>

#define THREADS 3
#define SHORT_THREADS 24
#define EXIT_ROUNDS 16
#define EXEC_TID_OLD "/tmp/b10-exec-tid-old"
#define EXEC_TID_NEW "/tmp/b10-exec-tid-new"
#define EXEC_TID_ADDR 0x3e000000UL
#define SYS_SET_TID_ADDRESS 96

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

static int never[2];

// blocks for good in a read nobody will ever answer
static void*blocked(void*arg){
	char c;
	(void)arg;
	(void)!read(never[0],&c,1);
	return NULL;
}

static uint64_t ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

// bounded, so a thread that never dies fails the test instead of hanging it
static pid_t wait_within(pid_t pid,int*status,uint64_t limit){
	struct timespec tick={.tv_nsec=1000000};
	uint64_t end=ms()+limit;
	pid_t n;
	while((n=waitpid(pid,status,WNOHANG))==0&&ms()<end)nanosleep(&tick,NULL);
	return n;
}

/*
 * The child's threads share the write end of a pipe only the child holds:
 * the parent's read end sees end of file once the last of them is gone,
 * which must already be so when wait reports the child killed.
 */
static void test_kill_threads(int sig){
	int alive[2],status=0;
	ssize_t got;
	pid_t pid,n;
	char c=0;
	if(pipe(alive)){
		check(false,"a pipe for the threads to hold");
		return;
	}
	if(!(pid=fork())){
		pthread_t t;
		close(alive[0]);
		if(pipe(never))_exit(2);
		for(int i=0;i<THREADS;i++)if(pthread_create(&t,NULL,blocked,NULL))_exit(3);
		(void)!write(alive[1],"r",1);
		blocked(NULL);
		_exit(4);
	}
	close(alive[1]);
	check(pid>0,"fork a child with threads");
	if(pid<0){
		close(alive[0]);
		return;
	}
	check(read(alive[0],&c,1)==1&&c=='r',"the child's threads are running");
	check(kill(pid,sig)==0,"the signal reaches the process");
	n=wait_within(pid,&status,2000);
	check(n==pid&&WIFSIGNALED(status)&&WTERMSIG(status)==sig,"wait reports the process killed");
	fcntl(alive[0],F_SETFL,O_NONBLOCK);
	got=read(alive[0],&c,1);
	check(got==0,sig==SIGKILL?
		"SIGKILL leaves none of the process's threads running":
		"a fatal signal leaves none of the process's threads running");
	if(n!=pid)wait_within(pid,&status,2000);
	close(alive[0]);
}

static pid_t first_child;

// left alone by a leader that ended first: what it forked is still this process's to wait for
static void*after_leader(void*arg){
	struct timespec pause={.tv_nsec=50000000};
	int status=0;
	pid_t second;
	(void)arg;
	nanosleep(&pause,NULL);
	if(waitpid(first_child,&status,0)!=first_child||!WIFEXITED(status)||WEXITSTATUS(status)!=5)_exit(10);
	if(!(second=fork()))_exit(6);
	if(second<0||waitpid(second,&status,0)!=second||!WIFEXITED(status)||WEXITSTATUS(status)!=6)_exit(11);
	_exit(0);
}

/*
 * A process whose leader ends first goes on in its other threads: its
 * children stay its own, to be waited for there, not handed to init.
 */
static void test_leader_first(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		pthread_t t;
		struct timespec pause={.tv_nsec=100000000};
		if(!(first_child=fork())){
			nanosleep(&pause,NULL);
			_exit(5);
		}
		if(first_child<0||pthread_create(&t,NULL,after_leader,NULL))_exit(2);
		pthread_exit(NULL);
	}
	check(pid>0,"fork a child whose leader ends first");
	if(pid<0)return;
	check(wait_within(pid,&status,3000)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"its other thread still waits for the children it had, and for one it forks after");
}

static void*exits_seven(void*arg){
	(void)arg;
	_exit(7);
}

// exit from a thread other than the first is the process's status, not the SIGKILL that ended its leader
static void test_exit_from_thread(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		pthread_t t;
		if(pipe(never)||pthread_create(&t,NULL,exits_seven,NULL))_exit(2);
		blocked(NULL);
		_exit(3);
	}
	check(pid>0,"fork a child that exits from a thread");
	if(pid<0)return;
	check(wait_within(pid,&status,3000)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==7,
		"wait reports the status it exited with, not its leader killed");
}

// the Linux arm64 number for the call that ends one thread
#define SYS_THREAD_EXIT 93

static volatile int exit_returned;

/*
 * The thread exit system call ends a thread. If it ever returns the thread
 * goes on where it should have stopped, which the status below reports.
 */
static void*exit_never_returns(void*arg){
	(void)arg;
	syscall(SYS_THREAD_EXIT,0,0,0,0,0,0);
	exit_returned=1;
	_exit(90);
	return NULL;
}

static void*short_thread(void*arg){
	(void)arg;
	return NULL;
}

static volatile int signal_rounds;
static volatile int signal_seen;

static void exit_signal_handler(int sig){
	(void)sig;
	signal_seen++;
}

static void*signal_sender(void*arg){
	pid_t pid=*(pid_t*)arg;
	while(signal_rounds<EXIT_ROUNDS){
		(void)kill(pid,SIGUSR1);
		(void)usleep(1000);
	}
	return NULL;
}

/*
 * Many short threads return from their start routine while other threads
 * end with the exit system call and the process is signalled. Any exit that
 * came back would set the marker, and a thread that did not end would keep
 * the join from returning.
 */
static void test_exit_contract(void){
	for(int round=0;round<EXIT_ROUNDS;round++){
		struct sigaction action;
		pthread_t short_threads[SHORT_THREADS],exit_threads[THREADS];
		pthread_t sender;
		bool reaped;
		int status=0;
		pid_t pid;
		memset(&action,0,sizeof(action));
		action.sa_handler=exit_signal_handler;
		sigemptyset(&action.sa_mask);
		(void)sigaction(SIGUSR1,&action,NULL);
		signal_rounds=0;
		exit_returned=0;
		if(!(pid=fork())){
			pid_t self=getpid();
			if(pthread_create(&sender,NULL,signal_sender,&self))_exit(2);
			for(int i=0;i<THREADS;i++)
				if(pthread_create(&exit_threads[i],NULL,exit_never_returns,NULL))_exit(3);
			for(int i=0;i<SHORT_THREADS;i++)
				if(pthread_create(&short_threads[i],NULL,short_thread,NULL))_exit(5);
			for(int i=0;i<SHORT_THREADS;i++)
				if(pthread_join(short_threads[i],NULL))_exit(6);
			/*
			 * The sender sends its first signal before it looks at the
			 * rounds. Wait for it to land while the exit threads are
			 * still there, so the stress always runs with a signal seen
			 * however the threads were scheduled.
			 */
			for(int i=0;i<1000&&!signal_seen;i++)usleep(1000);
			signal_rounds=EXIT_ROUNDS;
			(void)!pthread_join(sender,NULL);
			_exit(exit_returned?7:(signal_seen?0:8));
		}
		check(pid>=0,"fork a process whose threads end with exit");
		if(pid<0)return;
		reaped=wait_within(pid,&status,3000)==pid;
		check(reaped&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"no thread exit returned while short threads, exit groups and signals raced");
		check(reaped&&WIFEXITED(status)&&WEXITSTATUS(status)!=8,
			"the signal handler ran during the exit stress");
		if(!reaped||!WIFEXITED(status)||WEXITSTATUS(status)!=0)break;
	}
}

#define DETACH_FILE "/tmp/ktest-exec-detach"

extern char**environ;

static int detach_fd,detach_block[2];

static void*detach_writer(void*arg){
	(void)arg;
	for(;;){
		if(lseek(detach_fd,0,SEEK_END)<0)continue;
		(void)!write(detach_fd,"x",1);
	}
	return NULL;
}

static void*detach_blocked(void*arg){
	char c;
	(void)arg;
	(void)!read(detach_block[0],&c,1);
	return NULL;
}

/*
 * execve replaces the whole process, so the threads it had are gone once it
 * returns to user mode. A writer left behind would keep appending after the
 * new image wrote, and a blocked one would keep the process alive after it
 * ended, so the file and the wait tell of either.
 */
static void test_exec_detach(void){
	static const char written[]="done";
	int status=0;
	char got[16]={0};
	ssize_t n;
	pid_t pid;
	int fd;
	(void)unlink(DETACH_FILE);
	if(pipe(detach_block)){
		check(false,"a pipe for a thread to block on across exec");
		return;
	}
	pid=fork();
	if(!pid){
		struct timespec pause={.tv_nsec=100000000};
		pthread_t t;
		char*argv[]={"/bin/sh","-c","printf done > "DETACH_FILE,NULL};
		if((detach_fd=open(DETACH_FILE,O_RDWR|O_CREAT|O_TRUNC|O_APPEND,0644))<0)_exit(2);
		for(int i=0;i<4;i++)
			if(pthread_create(&t,NULL,detach_writer,NULL))_exit(3);
		for(int i=0;i<4;i++)
			if(pthread_create(&t,NULL,detach_blocked,NULL))_exit(4);
		nanosleep(&pause,NULL);
		execve(argv[0],argv,environ);
		_exit(5);
	}
	close(detach_block[0]);
	close(detach_block[1]);
	check(pid>0,"fork a threaded process that execs");
	if(pid<0)return;
	check(wait_within(pid,&status,5000)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"exec ends the threads the old image had");
	if((fd=open(DETACH_FILE,O_RDONLY))>=0){
		n=read(fd,&got,sizeof(got)-1);
		close(fd);
	}else n=-1;
	check(n==(ssize_t)sizeof(written)-1&&!memcmp(got,written,sizeof(written)-1),
		"no thread of the replaced image wrote after it ran");
	(void)unlink(DETACH_FILE);
}

static int exec_tid_map(const char*path,uint32_t value){
	void*map;
	int fd;
	if((fd=open(path,O_RDWR|O_CREAT|O_TRUNC,0600))<0||ftruncate(fd,4096))return 1;
	map=mmap((void*)EXEC_TID_ADDR,4096,PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_FIXED,fd,0);
	close(fd);
	if(map==MAP_FAILED||map!=(void*)EXEC_TID_ADDR)return 2;
	*(volatile uint32_t*)map=value;
	return 0;
}

int ktest_exec_clear_tid_child(const char*path,const char*address){
	char*end=NULL;
	unsigned long at=strtoul(address,&end,0);
	if(!end||*end||at!=EXEC_TID_ADDR)return 2;
	if(exec_tid_map(path,0x13579bdfU))return 3;
	_exit(0);
}

int ktest_exec_clear_tid_parent(void){
	char address[32];
	char*argv[]={"ktest","--exec-clear-tid-child",EXEC_TID_NEW,address,NULL};
	(void)unlink(EXEC_TID_OLD);
	(void)unlink(EXEC_TID_NEW);
	if(exec_tid_map(EXEC_TID_OLD,0x2468ace0U))_exit(2);
	if(syscall(SYS_SET_TID_ADDRESS,(uintn_t)EXEC_TID_ADDR,0,0,0,0,0)!=getpid())
		_exit(3);
	snprintf(address,sizeof(address),"0x%lx",EXEC_TID_ADDR);
	execve("/usr/bin/ktest",argv,environ);
	_exit(4);
}

void test_threads(void){
	test_kill_threads(SIGKILL);
	test_kill_threads(SIGTERM);
	test_leader_first();
	test_exit_from_thread();
	test_exit_contract();
	test_exec_detach();
}

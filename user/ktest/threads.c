/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Threads and the end of their process: a fatal signal, like exit_group,
 * ends every thread of the process, and wait reports the process only once
 * none of them runs any more.
 */
#include<fcntl.h>
#include<pthread.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<time.h>
#include<unistd.h>
#include<sys/wait.h>

#define THREADS 3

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

void test_threads(void){
	test_kill_threads(SIGKILL);
	test_kill_threads(SIGTERM);
}

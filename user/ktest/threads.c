/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Threads and the end of their process: a fatal signal, like exit_group,
 * ends every thread of the process, and wait reports the process only once
 * none of them runs any more.
 */
#include<tests/wait.h>
#include<fcntl.h>
#include<poll.h>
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
#include<sys/pidfd.h>
#include<sys/wait.h>
#include<syscall.h>
#include<sys/syscall.h>

#define THREADS 3
#define SHORT_THREADS 24
#define EXIT_ROUNDS 16
#define EXEC_TID_OLD "/tmp/b10-exec-tid-old"
#define EXEC_TID_NEW "/tmp/b10-exec-tid-new"
#define EXEC_TID_ADDR 0x3e000000UL
#define SYS_SET_TID_ADDRESS SYS_set_tid_address
#ifndef CLONE_FILES
#define CLONE_FILES 0x00000400UL
#endif
#ifndef CLONE_VM
#define CLONE_VM 0x00000100UL
#endif
#ifndef CLONE_SIGHAND
#define CLONE_SIGHAND 0x00000800UL
#endif
#define EXEC_FILES_PATH "/tmp/ktest-exec-files"

extern void ktest_check(bool ok,const char*what);
extern int __clone(
	int(*fn)(void*),void*stack,uintn_t flags,void*arg,
	int*parent_tid,void*tls,int*child_tid
);
#define check ktest_check

static int never[2];

// blocks for good in a read nobody will ever answer
static void*blocked(void*arg){
	char c;
	(void)arg;
	(void)!read(never[0],&c,1);
	return NULL;
}

static pid_t wait_child(pid_t pid,int*status){
	pid_t n;
	{
		test_wait _do_wait=test_wait_begin("do/while n<0&&errno==EINTR",__FILE__,__LINE__);
		do n=test_waitpid(pid,status,0);while(((n<0&&errno==EINTR) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return n;
}

static int reap_child_timeout(pid_t pid,int*status,unsigned timeout_ms){
	struct timespec pause={.tv_nsec=10000000};
	for(unsigned elapsed=0;elapsed<timeout_ms;elapsed+=10){
		pid_t done=waitpid(pid,status,WNOHANG);
		if(done==pid)return 0;
		if(done<0)return -1;
		nanosleep(&pause,NULL);
	}
	return -1;
}

static int wait_child_timeout(pid_t pid,int*status,unsigned timeout_ms){
	if(!reap_child_timeout(pid,status,timeout_ms))return 0;
	kill(pid,SIGKILL);
	(void)reap_child_timeout(pid,status,2000);
	return -1;
}

static bool poll_readable(int fd,unsigned timeout_ms){
	struct pollfd event={.fd=fd,.events=POLLIN};
	return poll(&event,1,(int)timeout_ms)==1&&(event.revents&POLLIN);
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
	n=wait_child(pid,&status);
	check(n==pid&&WIFSIGNALED(status)&&WTERMSIG(status)==sig,"wait reports the process killed");
	fcntl(alive[0],F_SETFL,O_NONBLOCK);
	got=read(alive[0],&c,1);
	check(got==0,sig==SIGKILL?
		"SIGKILL leaves none of the process's threads running":
		"a fatal signal leaves none of the process's threads running");
	if(n!=pid)wait_child(pid,&status);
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
	check(wait_child(pid,&status)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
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
	check(wait_child(pid,&status)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==7,
		"wait reports the status it exited with, not its leader killed");
}

#define SYS_THREAD_EXIT SYS_exit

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

static void shared_pending_handler(int sig){
	(void)sig;
	_exit(0);
}

typedef struct shared_pending_state{
	int gate;
	int leader_gone;
	volatile int worker_ready;
}shared_pending_state;

static void*shared_pending_worker(void*arg){
	shared_pending_state*state=arg;
	sigset_t set;
	char c;
	sigemptyset(&set);
	sigaddset(&set,SIGTERM);
	if(sigprocmask(SIG_BLOCK,&set,NULL))_exit(40);
	__atomic_store_n(&state->worker_ready,1,__ATOMIC_RELEASE);
	while(read(state->leader_gone,&c,1)<0&&errno==EINTR);
	if(sigprocmask(SIG_UNBLOCK,&set,NULL))_exit(41);
	{
		struct timespec pause={.tv_nsec=200000000};
		nanosleep(&pause,NULL);
	}
	_exit(42);
}

/*
 * Both threads block SIGTERM. The leader exits after the process-directed
 * signal is queued, before the worker unblocks it; the group pending signal
 * must survive that exit and run in the worker.
 */
static void test_shared_pending(void){
	struct sigaction action,old;
	pthread_t worker;
	shared_pending_state state;
	sigset_t set,oldmask;
	int ready[2],go[2],gone[2];
	int status=0;
	char c='g';
	pid_t pid;
	bool action_set=false;
	memset(&action,0,sizeof(action));
	action.sa_handler=shared_pending_handler;
	sigemptyset(&action.sa_mask);
	if(sigaction(SIGTERM,&action,&old)||pipe(ready)||pipe(go)||pipe(gone)){
		check(false,"prepare process-shared pending fixture");
		return;
	}
	action_set=true;
	sigemptyset(&set);
	sigaddset(&set,SIGTERM);
	if(sigprocmask(SIG_BLOCK,&set,&oldmask))return;
	if(!(pid=fork())){
		close(ready[0]);
		close(go[1]);
		close(gone[0]);
		state.gate=go[0];
		state.leader_gone=gone[1];
		if(sigprocmask(SIG_BLOCK,&set,NULL))_exit(2);
		if(pthread_create(&worker,NULL,shared_pending_worker,&state))_exit(3);
		while(!__atomic_load_n(&state.worker_ready,__ATOMIC_ACQUIRE))usleep(1000);
		if(write(ready[1],"r",1)!=1)_exit(4);
		if(read(state.gate,&c,1)!=1)_exit(5);
		(void)!write(state.leader_gone,"x",1);
		pthread_exit(NULL);
	}
	(void)sigprocmask(SIG_SETMASK,&oldmask,NULL);
	(void)sigaction(SIGTERM,&old,NULL);
	action_set=false;
	close(ready[1]);
	close(go[0]);
	close(gone[1]);
	check(pid>0,"fork a process whose threads block the same signal");
	if(pid<0)goto out;
	if(read(ready[0],&c,1)!=1){
		check(false,"the blocked threads are ready");
		goto reap;
	}
	check(kill(pid,SIGTERM)==0,"a process-directed signal is queued");
	(void)!write(go[1],"g",1);
reap:
	check(wait_child(pid,&status)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"shared pending survives the fallback thread and reaches the worker");
out:
	if(action_set)(void)sigaction(SIGTERM,&old,NULL);
	close(ready[0]);
	close(go[1]);
	close(gone[0]);
}

static void*ref_stress_thread(void*arg){
	(void)arg;
	struct timespec pause={.tv_nsec=1000000};
	for(unsigned i=0;i<2000;i++)nanosleep(&pause,NULL);
	return NULL;
}

/*
 * pid lookups take scheduler and reference locks while the target's timer
 * sleepers keep expiring. Lock handlers exercise the same paths.
 */
static void test_ref_lock_stress(void){
	pthread_t threads[8];
	struct timespec pause={.tv_nsec=1000000};
	siginfo_t info;
	int status=0,fd;
	pid_t pid;
	if(!(pid=fork())){
		for(unsigned i=0;i<ARRAYLEN(threads);i++)
			if(pthread_create(&threads[i],NULL,ref_stress_thread,NULL))_exit(2);
		for(unsigned i=0;i<2000;i++)nanosleep(&pause,NULL);
		_exit(0);
	}
	check(pid>0,"fork timer-expiring threads for reference stress");
	if(pid<0)return;
	for(unsigned i=0;i<4000;i++){
		(void)kill(pid,0);
		fd=pidfd_open(pid,0);
		if(fd>=0)close(fd);
		(void)waitid(P_PID,pid,&info,WEXITED|WNOHANG);
	}
	check(wait_child(pid,&status)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"task lookups and timer expiry complete under SMP stress");
}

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
			test_wait_while(!signal_seen)usleep(1000);
			signal_rounds=EXIT_ROUNDS;
			(void)!pthread_join(sender,NULL);
			_exit(exit_returned?7:(signal_seen?0:8));
		}
		check(pid>=0,"fork a process whose threads end with exit");
		if(pid<0)return;
			reaped=wait_child(pid,&status)==pid;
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
	check(wait_child(pid,&status)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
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

struct exec_files_fds{
	int ready[2],ctl[2];
};

static int exec_files_child(void*argument){
	struct exec_files_fds*fds=argument;
	int fd,flags;
	char byte;
	if((fd=open(EXEC_FILES_PATH,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600))<0)
		_exit(10);
	if(write(fds->ready[1],"r",1)!=1)_exit(11);
	if(!poll_readable(fds->ctl[0],5000))_exit(12);
	if(read(fds->ctl[0],&byte,1)!=1)_exit(12);
	flags=fcntl(fd,F_GETFD);
	if(flags<0||!(flags&FD_CLOEXEC))_exit(13);
	if(write(fd,"x",1)!=1)_exit(14);
	close(fd);
	unlink(EXEC_FILES_PATH);
	_exit(0);
}

int ktest_exec_files_parent(void){
	static char stack[65536];
	char child_text[32],ctl_text[32];
	char*argv[]={"ktest","--exec-files-after",child_text,ctl_text,NULL};
	char byte;
	struct exec_files_fds fds;
	int status=0;
	pid_t child;
	(void)unlink(EXEC_FILES_PATH);
	if(pipe(fds.ready)||pipe(fds.ctl))return 2;
	child=__clone(exec_files_child,stack+sizeof(stack),
		CLONE_FILES|SIGCHLD,&fds,NULL,NULL,NULL);
	if(child<0)return 3;
	if(!poll_readable(fds.ready[0],2000)||read(fds.ready[0],&byte,1)!=1||byte!='r'){
		kill(child,SIGKILL);
		(void)wait_child_timeout(child,&status,2000);
		return 4;
	}
	snprintf(child_text,sizeof(child_text),"%d",(int)child);
	snprintf(ctl_text,sizeof(ctl_text),"%d",fds.ctl[1]);
	execve("/usr/bin/ktest",argv,environ);
	kill(child,SIGKILL);
	(void)wait_child_timeout(child,&status,2000);
	_exit(5);
}

int ktest_exec_files_after(const char*child_text,const char*ctl_text){
	char*end=NULL;
	pid_t child=(pid_t)strtol(child_text,&end,10);
	int ctl=(int)strtol(ctl_text,&end,10),status=0;
	if(child<=0||ctl<0)return 2;
	if(write(ctl,"r",1)!=1){
		kill(child,SIGKILL);
		(void)wait_child_timeout(child,&status,2000);
		return 2;
	}
	close(ctl);
	if(wait_child_timeout(child,&status,10000))return 3;
	if(WIFEXITED(status)&&WEXITSTATUS(status)==0)return 0;
	if(WIFEXITED(status))return 32+WEXITSTATUS(status);
	return 64+WTERMSIG(status);
}

static volatile sig_atomic_t exec_sighand_seen;

static void exec_sighand_handler(int signal){
	(void)signal;
	exec_sighand_seen=1;
}

static int exec_sighand_child(void*argument){
	int ready=*(int*)argument;
	sigset_t block,old,wait;
	struct sigaction action={
		.sa_handler=exec_sighand_handler,
		.sa_flags=0,
	};
	sigemptyset(&action.sa_mask);
	sigemptyset(&block);
	sigaddset(&block,SIGUSR1);
	if(sigaction(SIGUSR1,&action,NULL))_exit(10);
	if(sigprocmask(SIG_BLOCK,&block,&old))_exit(11);
	if(write(ready,"r",1)!=1)_exit(11);
	while(!exec_sighand_seen){
		wait=old;
		sigdelset(&wait,SIGUSR1);
		sigsuspend(&wait);
	}
	_exit(0);
}

int ktest_exec_sighand_parent(void){
	static char stack[65536];
	char child_text[32];
	char*argv[]={"ktest","--exec-sighand-after",child_text,NULL};
	char byte;
	int ready[2];
	int status=0;
	pid_t child;
	if(pipe(ready))return 2;
	child=__clone(exec_sighand_child,stack+sizeof(stack),
		CLONE_VM|CLONE_SIGHAND|SIGCHLD,&ready[1],NULL,NULL,NULL);
	if(child<0)return 3;
	(void)!close(ready[1]);
	if(!poll_readable(ready[0],2000)||read(ready[0],&byte,1)!=1){
		kill(child,SIGKILL);
		(void)wait_child_timeout(child,&status,2000);
		return 4;
	}
	snprintf(child_text,sizeof(child_text),"%d",(int)child);
	execve("/usr/bin/ktest",argv,environ);
	kill(child,SIGKILL);
	(void)wait_child_timeout(child,&status,2000);
	_exit(5);
}

int ktest_exec_sighand_after(const char*child_text){
	char*end=NULL;
	pid_t child=(pid_t)strtol(child_text,&end,10);
	int status=0;
	if(child<=0)return 2;
	if(kill(child,SIGUSR1)){
		(void)wait_child_timeout(child,&status,2000);
		return 2;
	}
	if(wait_child_timeout(child,&status,10000))return 3;
	if(WIFEXITED(status)&&WEXITSTATUS(status)==0)return 0;
	if(WIFEXITED(status))return 32+WEXITSTATUS(status);
	return 64+WTERMSIG(status);
}

void test_threads(void){
	test_shared_pending();
	test_ref_lock_stress();
	test_kill_threads(SIGKILL);
	test_kill_threads(SIGTERM);
	test_leader_first();
	test_exit_from_thread();
	test_exit_contract();
	test_exec_detach();
}

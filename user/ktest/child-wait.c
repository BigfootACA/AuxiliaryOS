/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Waits for children that sleep until something happens: each change that
 * ends one is made while the parent is asleep in it already. Nothing looks
 * again by itself, so a change that wakes nobody leaves the wait for good.
 * Whoever makes the change does not end after it, which would wake it too.
 */
#include<defines.h>
#include<errno.h>
#include<pthread.h>
#include<sched.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<sys/signalfd.h>
#include<sys/syscall.h>
#include<sys/wait.h>
#include"access-clone.h"

extern void ktest_check(bool ok,const char*what);

// long enough for the parent to be asleep, and how long any of it may take
#define ASLEEP_MS 300
#define DEADLINE_MS 10000
#define QUIET_MS 1000

static uint64_t now_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static void pause_ms(unsigned ms){
	struct timespec ts={.tv_sec=ms/1000,.tv_nsec=(int64_t)(ms%1000)*1000000};
	while(nanosleep(&ts,&ts)<0&&errno==EINTR);
}

static noreturn void stay(void){
	for(;;)pause();
}

static bool exited(int status,int code){
	return WIFEXITED(status)&&WEXITSTATUS(status)==code;
}

// a case is the leader of a group of its own, and all of the group goes with it
static void run(int(*fn)(void),const char*what){
	uint64_t end=now_ms()+DEADLINE_MS;
	int status=0,r=-1;
	pid_t got,pid=fork();
	if(!pid){
		setpgid(0,0);
		_exit(fn());
	}
	while(pid>0&&!(got=waitpid(pid,&status,WNOHANG))&&now_ms()<end)pause_ms(10);
	if(pid>0&&got==pid&&WIFEXITED(status))r=WEXITSTATUS(status);
	if(r)printf("  %s: %s %d\n",what,!got?"still waits after its deadline,":"failed at",r);
	if(pid>0)kill(-pid,SIGKILL);
	for(end=now_ms()+DEADLINE_MS;pid>0&&!got&&now_ms()<end;pause_ms(10))got=waitpid(pid,NULL,WNOHANG);
	ktest_check(!r,what);
}

static int wait_stop(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		pause_ms(ASLEEP_MS);
		raise(SIGSTOP);
		stay();
	}
	return waitpid(pid,&status,WUNTRACED)==pid&&WIFSTOPPED(status)&&WSTOPSIG(status)==SIGSTOP?0:1;
}

static pid_t stopped_child(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		raise(SIGSTOP);
		stay();
	}
	return waitpid(pid,&status,WUNTRACED)==pid&&WIFSTOPPED(status)?pid:-1;
}

static void signal_later(pid_t pid,int sig){
	if(fork())return;
	pause_ms(ASLEEP_MS);
	kill(pid,sig);
	stay();
}

static int wait_continue(void){
	siginfo_t info={0};
	int status=0;
	pid_t pid=stopped_child();
	if(pid<0)return 1;
	signal_later(pid,SIGCONT);
	if(waitid(P_PID,(id_t)pid,&info,WCONTINUED)||info.si_code!=CLD_CONTINUED)return 2;
	if((pid=stopped_child())<0)return 3;
	signal_later(pid,SIGCONT);
	return waitpid(pid,&status,WCONTINUED)==pid&&WIFCONTINUED(status)?0:4;
}

static int wait_exit(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		pause_ms(ASLEEP_MS);
		_exit(7);
	}
	return waitpid(pid,&status,0)==pid&&exited(status,7)?0:1;
}

// ends with a signal while it is stopped
static int wait_kill_stopped(void){
	int status=0;
	pid_t pid=stopped_child();
	if(pid<0)return 1;
	signal_later(pid,SIGKILL);
	return waitpid(pid,&status,0)==pid&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL?0:2;
}

static void*end_later(void*arg){
	(void)arg;
	pause_ms(ASLEEP_MS);
	return NULL;
}

static int wait_last_thread(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		pthread_t t;
		if(pthread_create(&t,NULL,end_later,NULL))_exit(7);
		pthread_exit(NULL);
	}
	return waitpid(pid,&status,0)==pid&&exited(status,0)?0:1;
}

static void*exec_later(void*arg){
	char*args[]={"/bin/ktest","--exit-only",NULL};
	(void)arg;
	pause_ms(ASLEEP_MS);
	execv(args[0],args);
	_exit(7);
}

static int wait_thread_exec(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		pthread_t t;
		if(pthread_create(&t,NULL,exec_later,NULL))_exit(8);
		pthread_exit(NULL);
	}
	return waitpid(pid,&status,0)==pid&&exited(status,0)?0:1;
}

static int wait_autoreap(void){
	pid_t pid;
	if(signal(SIGCHLD,SIG_IGN)==SIG_ERR)return 1;
	if(!(pid=fork())){
		pause_ms(ASLEEP_MS);
		_exit(7);
	}
	return waitpid(pid,NULL,0)==-1&&errno==ECHILD?0:2;
}

/*
 * A child that ended below another, which hands it over as it ends. The
 * wait is for the group of the first, where one that lives on is as well.
 */
static int wait_orphan(void){
	int fds[2],status=0;
	pid_t group,middle,leaf;
	if(prctl(PR_SET_CHILD_SUBREAPER,1)||pipe(fds))return 1;
	if(!(group=fork()))stay();
	if(setpgid(group,group))return 2;
	if(!(middle=fork())){
		siginfo_t info;
		if(!(leaf=fork())){
			if(setpgid(0,group))_exit(8);
			_exit(7);
		}
		if(waitid(P_PID,(id_t)leaf,&info,WEXITED|WNOWAIT))_exit(1);
		(void)write(fds[1],&leaf,sizeof(leaf));
		pause_ms(ASLEEP_MS);
		_exit(0);
	}
	if(read(fds[0],&leaf,sizeof(leaf))!=sizeof(leaf))return 3;
	pid_t got=waitpid(-group,&status,0);
	kill(group,SIGKILL);
	return got==leaf&&exited(status,7)?0:4;
}

// one that stopped below another, which ends without having asked
static int wait_stopped_orphan(void){
	int fds[2],status=0;
	pid_t middle,leaf;
	if(prctl(PR_SET_CHILD_SUBREAPER,1)||pipe(fds))return 1;
	if(!(middle=fork())){
		siginfo_t info;
		if(!(leaf=fork())){
			raise(SIGSTOP);
			stay();
		}
		if(waitid(P_PID,(id_t)leaf,&info,WSTOPPED|WNOWAIT))_exit(1);
		(void)write(fds[1],&leaf,sizeof(leaf));
		pause_ms(ASLEEP_MS);
		_exit(0);
	}
	if(read(fds[0],&leaf,sizeof(leaf))!=sizeof(leaf))return 2;
	// a stop is all this waits for, so the end of the other does not end it
	siginfo_t info;
	if(waitid(P_ALL,0,&info,WSTOPPED)||info.si_pid!=leaf||info.si_code!=CLD_STOPPED)return 3;
	return waitpid(middle,&status,0)==middle&&exited(status,0)?0:4;
}

static void*wait_stop_only(void*arg){
	siginfo_t info;
	return (void*)(intptr_t)(waitid(P_PID,(id_t)*(pid_t*)arg,&info,WSTOPPED)==-1&&errno==ECHILD?0:1);
}

// one thread takes the child another waits for the stop of
static int wait_taken(void){
	void*result=(void*)1;
	pthread_t t;
	pid_t pid=fork();
	if(!pid){
		pause_ms(ASLEEP_MS);
		_exit(7);
	}
	if(pthread_create(&t,NULL,wait_stop_only,&pid))return 1;
	pause_ms(ASLEEP_MS*2);
	if(waitpid(pid,NULL,0)!=pid)return 2;
	if(pthread_join(t,&result))return 3;
	return result?4:0;
}

static int leaves_group(bool session){
	pid_t pid=fork();
	int r=0;
	if(!pid){
		pause_ms(ASLEEP_MS);
		if(session?setsid()<0:setpgid(0,0))_exit(7);
		stay();
	}
	if(waitpid(0,NULL,0)!=-1||errno!=ECHILD)r=1;
	// out of the group that is killed after the case
	kill(pid,SIGKILL);
	return r;
}

static int wait_setpgid(void){
	return leaves_group(false);
}

static int wait_setsid(void){
	return leaves_group(true);
}

// killed and reaped with its pid namespace, whose first process ends
static int wait_namespace(void){
	siginfo_t info;
	pid_t first,pid;
	if(unshare(CLONE_NEWPID))return 1;
	if(!(first=fork())){
		pause_ms(ASLEEP_MS);
		_exit(0);
	}
	if(first<0||(pid=fork())<0)return 2;
	if(!pid)stay();
	return waitid(P_PID,(id_t)pid,&info,WSTOPPED)==-1&&errno==ECHILD?0:3;
}

static volatile sig_atomic_t told_code,told_pid,told_uid,told_status,told_stops;

static void told(int sig,siginfo_t*info,void*context){
	(void)sig;(void)context;
	told_code=info->si_code;
	told_pid=info->si_pid;
	told_uid=(int)info->si_uid;
	told_status=info->si_status;
	told_stops++;
}

static int told_of(pid_t pid,int code,int status){
	uint64_t end=now_ms()+3000;
	while(told_code!=code&&now_ms()<end)pause_ms(5);
	return told_code==code&&told_pid==pid&&told_status==status;
}

// SIGCHLD says that a child stopped or continued, and is not sent with SA_NOCLDSTOP
static int told_continue(void){
	struct sigaction action={.sa_sigaction=told,.sa_flags=SA_SIGINFO};
	int status=0;
	pid_t pid;
	if(sigaction(SIGCHLD,&action,NULL))return 1;
	if(!(pid=fork()))stay();
	if(kill(pid,SIGSTOP)||!told_of(pid,CLD_STOPPED,SIGSTOP))return 2;
	if(kill(pid,SIGCONT)||!told_of(pid,CLD_CONTINUED,SIGCONT))return 3;
	action.sa_flags|=SA_NOCLDSTOP;
	if(sigaction(SIGCHLD,&action,NULL))return 4;
	told_stops=0;
	if(kill(pid,SIGSTOP)||waitpid(pid,&status,WUNTRACED)!=pid||!WIFSTOPPED(status))return 5;
	if(kill(pid,SIGCONT)||waitpid(pid,&status,WCONTINUED)!=pid||!WIFCONTINUED(status))return 6;
	pause_ms(50);
	return told_stops?7:0;
}

static bool tell(int flags){
	struct sigaction action={.sa_sigaction=told,.sa_flags=SA_SIGINFO|flags};
	told_code=told_pid=told_uid=told_status=told_stops=0;
	return !sigaction(SIGCHLD,&action,NULL);
}

// SIGCHLD says how a child ended, and whose it was
static int told_end(void){
	pid_t pid;
	if(!tell(0))return 1;
	if(!(pid=fork()))_exit(setuid(1000)?8:7);
	if(!told_of(pid,CLD_EXITED,7)||told_uid!=1000||waitpid(pid,NULL,0)!=pid)return 2;
	if(!tell(0))return 3;
	if(!(pid=fork()))stay();
	if(kill(pid,SIGKILL)||!told_of(pid,CLD_KILLED,SIGKILL)||told_uid)return 4;
	if(waitpid(pid,NULL,0)!=pid)return 5;
	// one that is not kept for its parent is told of as well
	if(!tell(SA_NOCLDWAIT))return 6;
	if(!(pid=fork()))_exit(9);
	return told_of(pid,CLD_EXITED,9)?0:7;
}

// a process has not ended with its first thread, but with its last
static int told_last_thread(void){
	pid_t pid;
	if(!tell(0))return 1;
	if(!(pid=fork())){
		pthread_t t;
		if(pthread_create(&t,NULL,end_later,NULL))_exit(7);
		pthread_exit(NULL);
	}
	pause_ms(ASLEEP_MS/3);
	if(told_stops)return 2;
	return told_of(pid,CLD_EXITED,0)&&told_stops==1?0:3;
}

// of a child handed over and the one it was handed over by, each is told of as itself
static int told_orphan(void){
	int fds[2];
	pid_t middle,leaf;
	if(prctl(PR_SET_CHILD_SUBREAPER,1)||pipe(fds)||!tell(0))return 1;
	if(!(middle=fork())){
		siginfo_t info;
		if(!(leaf=fork()))_exit(7);
		while(waitid(P_PID,(id_t)leaf,&info,WEXITED|WNOWAIT))if(errno!=EINTR)_exit(1);
		(void)write(fds[1],&leaf,sizeof(leaf));
		_exit(5);
	}
	ssize_t got;
	while((got=read(fds[0],&leaf,sizeof(leaf)))<0&&errno==EINTR);
	if(got!=sizeof(leaf))return 2;
	if(!told_of(middle,CLD_EXITED,5)&&!told_of(leaf,CLD_EXITED,7))return 3;
	return waitpid(leaf,NULL,0)==leaf&&waitpid(middle,NULL,0)==middle?0:4;
}

static pid_t clone_silent(void){
	access_clone_args args={0};
	return (pid_t)syscall(SYS_clone3,(uintn_t)&args,sizeof(args),0,0,0,0);
}

// one cloned with no exit signal ends without a word, unless it ran another program
static int told_silent(void){
	char*args[]={"/bin/ktest","--exit-only",NULL};
	int status=0;
	pid_t pid;
	if(!tell(0))return 1;
	if(!(pid=clone_silent())){
		pause_ms(ASLEEP_MS);
		_exit(7);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!exited(status,7))return 2;
	pause_ms(50);
	if(told_stops)return 3;
	if(!(pid=clone_silent())){
		execv(args[0],args);
		_exit(8);
	}
	return told_of(pid,CLD_EXITED,0)&&waitpid(pid,NULL,0)==pid?0:4;
}

static void*read_end(void*arg){
	struct signalfd_siginfo info;
	pid_t pid;
	int fd;
	// until the first thread has ended, and left its namespaces
	pause_ms(ASLEEP_MS);
	if((fd=signalfd(-1,arg,SFD_CLOEXEC))<0)_exit(2);
	if(!(pid=fork()))_exit(7);
	if(read(fd,&info,sizeof(info))!=sizeof(info)||info.ssi_signo!=SIGCHLD)_exit(3);
	_exit(info.ssi_pid==(uint32_t)pid&&info.ssi_code==CLD_EXITED&&info.ssi_status==7?0:4);
}

// by its number in the pid namespace of the one told, though that one's first thread ended
static int told_namespace(void){
	static sigset_t mask;
	int status=0;
	pid_t first;
	if(unshare(CLONE_NEWPID))return 1;
	if(!(first=fork())){
		pid_t pid=fork();
		if(!pid){
			pthread_t t;
			sigemptyset(&mask);
			sigaddset(&mask,SIGCHLD);
			if(sigprocmask(SIG_BLOCK,&mask,NULL)||pthread_create(&t,NULL,read_end,&mask))_exit(1);
			pthread_exit(NULL);
		}
		_exit(waitpid(pid,&status,0)==pid&&WIFEXITED(status)?WEXITSTATUS(status):9);
	}
	if(waitpid(first,&status,0)!=first||!WIFEXITED(status))return 10;
	return WEXITSTATUS(status);
}

// asleep in a wait for a second, a process runs only to begin it and to end it
static int wait_quiet(void){
	for(unsigned i=0;i<2;i++){
		struct rusage before,after;
		siginfo_t info;
		int64_t used;
		long switches;
		pid_t pid=fork();
		if(!pid){
			pause_ms(QUIET_MS);
			_exit(7);
		}
		getrusage(RUSAGE_SELF,&before);
		if(i?waitid(P_PID,(id_t)pid,&info,WEXITED)!=0:waitpid(pid,NULL,0)!=pid)return 1;
		getrusage(RUSAGE_SELF,&after);
		switches=after.ru_nvcsw-before.ru_nvcsw;
		used=(after.ru_utime.tv_sec-before.ru_utime.tv_sec)*1000+
			(after.ru_utime.tv_usec-before.ru_utime.tv_usec)/1000;
		printf("  %s of %u ms: ran %ld times, %lld ms of CPU time\n",i?"waitid":"waitpid",
			QUIET_MS,switches,(long long)used);
		if(switches>10)return 2;
	}
	return 0;
}

void test_child_wait(void){
	printf("ktest: waits for children\n");
	run(wait_stop,"a sleeping wait sees a child stop");
	run(wait_continue,"a sleeping wait sees a child continue");
	run(wait_exit,"a sleeping wait sees a child end");
	run(wait_kill_stopped,"a sleeping wait sees a stopped child killed");
	run(wait_last_thread,"a sleeping wait sees the last thread of a child end after its first");
	run(wait_thread_exec,"a sleeping wait sees a child end that a later thread took over by exec");
	run(wait_autoreap,"a sleeping wait ends when its last child is not kept for it");
	run(wait_orphan,"a sleeping wait sees an ended child handed over by another");
	run(wait_stopped_orphan,"a sleeping wait sees a stopped child handed over by another");
	run(wait_taken,"a sleeping wait ends when another thread takes its child");
	run(wait_setpgid,"a sleeping wait for a group ends when its child leaves it");
	run(wait_setsid,"a sleeping wait for a group ends when its child makes a session");
	run(wait_namespace,"a sleeping wait ends when its child goes with a pid namespace");
	run(told_continue,"SIGCHLD says that a child stopped or continued, unless SA_NOCLDSTOP");
	run(told_end,"SIGCHLD says how a child ended, and whose it was");
	run(told_last_thread,"SIGCHLD comes once, as the last thread of a child ends");
	run(told_orphan,"SIGCHLD tells a child handed over from the one that had it");
	run(told_silent,"a child cloned with no exit signal ends without SIGCHLD, unless it ran exec");
	run(told_namespace,"SIGCHLD has the number of a child in the namespace of its parent");
	run(wait_quiet,"a wait for a child does not run until the child ends");
}

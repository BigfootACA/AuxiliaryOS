/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Waits for children that sleep until something happens: each change that
 * ends one is made while the parent is asleep in it already. Nothing looks
 * again by itself, so a change that wakes nobody leaves the wait for good.
 * Whoever makes the change does not end after it, which would wake it too.
 */
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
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

#ifndef CLONE_VM
#define CLONE_VM 0x00000100UL
#endif
#ifndef CLONE_VFORK
#define CLONE_VFORK 0x00004000UL
#endif
#ifndef CLONE_SIGHAND
#define CLONE_SIGHAND 0x00000800UL
#endif
#ifndef CLONE_THREAD
#define CLONE_THREAD 0x00010000UL
#endif
#ifndef SYS_tgkill
#if defined(__x86_64__)
#define SYS_tgkill 234
#else
#define SYS_tgkill 131
#endif
#endif

extern void ktest_check(bool ok,const char*what);
extern int __clone(
	int(*fn)(void*),void*stack,uintn_t flags,void*arg,
	int*parent_tid,void*tls,int*child_tid
);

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

/* A stop sent while it is stopped, and left by a SIGCONT for its thread alone, stops it again at once. */
static int stop_again(void){
	int status=0,left=0;
	pid_t pid=stopped_child();
	if(pid<0)return 1;
	for(unsigned i=0;i<1000&&!left;i++)
		if(kill(pid,SIGSTOP)||syscall(SYS_tgkill,pid,pid,SIGCONT)||
			waitpid(pid,&status,WUNTRACED)!=pid||!WIFSTOPPED(status))left=2;
	kill(pid,SIGKILL);
	return waitpid(pid,&status,0)==pid&&WIFSIGNALED(status)?left:3;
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

static void*stop_thread(void*arg){
	(void)arg;
	pause_ms(ASLEEP_MS);
	raise(SIGSTOP);
	stay();
}

// a child stops in a thread that is not its first, which ended or runs on
static int thread_pauses(bool ended){
	siginfo_t info={0};
	int status=0;
	pid_t pid=fork();
	if(!pid){
		pthread_t t;
		if(pthread_create(&t,NULL,stop_thread,NULL))_exit(7);
		if(ended)pthread_exit(NULL);
		stay();
	}
	if(waitid(P_PID,(id_t)pid,&info,WSTOPPED|WNOWAIT)||info.si_code!=CLD_STOPPED||info.si_status!=SIGSTOP)return 1;
	if(waitpid(pid,&status,WUNTRACED)!=pid||!WIFSTOPPED(status)||WSTOPSIG(status)!=SIGSTOP)return 2;
	// each is told of once
	if(waitpid(pid,&status,WUNTRACED|WNOHANG))return 3;
	signal_later(pid,SIGCONT);
	info.si_code=0;
	if(waitid(P_PID,(id_t)pid,&info,WCONTINUED|WNOWAIT)||info.si_code!=CLD_CONTINUED||info.si_pid!=pid)return 4;
	if(waitpid(pid,&status,WCONTINUED)!=pid||!WIFCONTINUED(status))return 5;
	if(waitpid(pid,&status,WCONTINUED|WUNTRACED|WNOHANG))return 6;
	kill(pid,SIGKILL);
	return waitpid(pid,&status,0)==pid&&WIFSIGNALED(status)?0:7;
}

static int wait_thread_ended(void){
	return thread_pauses(true);
}

static int wait_thread_other(void){
	return thread_pauses(false);
}

// one that ended has nothing else to say, though nobody asked while it had
static int wait_ended_continue(void){
	siginfo_t info={0};
	int status=0;
	pid_t pid=stopped_child();
	if(pid<0||kill(pid,SIGCONT)||kill(pid,SIGKILL))return 1;
	if(waitid(P_PID,(id_t)pid,&info,WEXITED|WNOWAIT)||info.si_code!=CLD_KILLED)return 2;
	// one that asks for nothing but that is told
	if(waitid(P_PID,(id_t)pid,&info,WCONTINUED|WNOWAIT)||info.si_code!=CLD_CONTINUED)return 4;
	return waitpid(pid,&status,WCONTINUED|WUNTRACED)==pid&&WIFSIGNALED(status)?0:3;
}

// a child that ended has no more to stop or continue, before the wait and during it
static int wait_ended_pause(void){
	static const int options[]={WSTOPPED,WCONTINUED};
	siginfo_t info;
	pid_t pid;
	for(size_t i=0;i<ARRAY_SIZE(options)*2;i++){
		if(!(pid=fork())){
			if(i>=ARRAY_SIZE(options))pause_ms(ASLEEP_MS);
			_exit(7);
		}
		if(i<ARRAY_SIZE(options)&&waitid(P_PID,(id_t)pid,&info,WEXITED|WNOWAIT))return 1;
		if(waitid(i&1?P_ALL:P_PID,(id_t)pid,&info,options[i%ARRAY_SIZE(options)])!=-1||errno!=ECHILD)return 2;
		if(waitid(P_PID,(id_t)pid,&info,WEXITED)||info.si_code!=CLD_EXITED||info.si_status!=7)return 3;
	}
	// what it had yet to report comes first, and then nothing does
	if((pid=stopped_child())<0||kill(pid,SIGCONT)||kill(pid,SIGKILL))return 4;
	if(waitid(P_PID,(id_t)pid,&info,WEXITED|WNOWAIT))return 5;
	if(waitid(P_PID,(id_t)pid,&info,WCONTINUED)||info.si_code!=CLD_CONTINUED)return 6;
	if(waitid(P_PID,(id_t)pid,&info,WCONTINUED)!=-1||errno!=ECHILD)return 7;
	// nor does it hide one that lives
	pid_t live=fork();
	if(!live)stay();
	signal_later(live,SIGSTOP);
	return waitid(P_ALL,0,&info,WSTOPPED)||info.si_pid!=live?8:0;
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

static volatile sig_atomic_t told_sig,told_code,told_pid,told_uid,told_status,told_stops;

static void told(int sig,siginfo_t*info,void*context){
	(void)context;
	told_sig=sig;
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

static bool tell_by(int sig,int flags){
	struct sigaction action={.sa_sigaction=told,.sa_flags=SA_SIGINFO|flags};
	told_sig=told_code=told_pid=told_uid=told_status=told_stops=0;
	return !sigaction(sig,&action,NULL);
}

static bool tell(int flags){
	return tell_by(SIGCHLD,flags);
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

static pid_t clone_with(uint64_t flags,uint64_t sig){
	access_clone_args args={.flags=flags,.exit_signal=sig};
	return (pid_t)syscall(SYS_clone3,(uintn_t)&args,sizeof(args),0,0,0,0);
}

static pid_t clone_silent(void){
	return clone_with(0,0);
}

/*
 * One cloned with another exit signal ends with that alone, whoever it is by
 * then, and is kept for its parent even by one that keeps no children. Its
 * stops and continues are told by SIGCHLD.
 */
static int told_signal(void){
	static const int signals[]={SIGUSR1,SIGWINCH,64};
	pid_t pid;
	for(size_t i=0;i<sizeof(signals)/sizeof(*signals);i++){
		int sig=signals[i];
		if(!tell(SA_NOCLDWAIT)||!tell_by(sig,0))return 1;
		if(!(pid=clone_with(0,(uint64_t)sig)))_exit(setuid(1000)?8:7);
		if(pid<0||!told_of(pid,CLD_EXITED,7)||told_sig!=sig||told_uid!=1000)return 2;
		pause_ms(50);
		if(told_stops!=1)return 3;
		if(waitpid(pid,NULL,0)!=-1||errno!=ECHILD||waitpid(pid,NULL,(int)__WCLONE)!=pid)return 4;
	}
	if(!tell(0)||!tell_by(SIGUSR1,0))return 1;
	if(!(pid=(pid_t)syscall(SYS_clone,SIGUSR1,0,0,0,0,0)))stay();
	if(pid<0||kill(pid,SIGSTOP)||!told_of(pid,CLD_STOPPED,SIGSTOP)||told_sig!=SIGCHLD)return 5;
	if(kill(pid,SIGKILL)||!told_of(pid,CLD_KILLED,SIGKILL)||told_sig!=SIGUSR1)return 6;
	return waitpid(pid,NULL,__WALL)==pid?0:7;
}

// what the program told_signal_exec runs hears of the child it was left
int ktest_exit_signal_heir(void){
	struct signalfd_siginfo info;
	sigset_t set;
	pid_t pid;
	sigemptyset(&set);
	sigaddset(&set,SIGUSR1);
	sigaddset(&set,SIGCHLD);
	struct pollfd ready={.fd=signalfd(-1,&set,SFD_CLOEXEC),.events=POLLIN};
	if(ready.fd<0||poll(&ready,1,DEADLINE_MS/2)!=1)return 10;
	if(read(ready.fd,&info,sizeof(info))!=sizeof(info))return 11;
	if(info.ssi_signo!=SIGCHLD)return 12;
	if((pid=waitpid(-1,NULL,__WALL))<=0||(uint32_t)pid!=info.ssi_pid)return 13;
	return poll(&ready,1,50)?14:0;
}

// the exit signal was agreed on with the program that asked for it, not with one run since
static int told_signal_exec(void){
	char*args[]={"/bin/ktest","--exit-signal-heir",NULL};
	sigset_t set;
	int fds[2];
	pid_t pid;
	char byte;
	sigemptyset(&set);
	sigaddset(&set,SIGUSR1);
	sigaddset(&set,SIGCHLD);
	if(sigprocmask(SIG_BLOCK,&set,NULL)||pipe2(fds,O_CLOEXEC))return 1;
	if(!(pid=clone_with(0,SIGUSR1))){
		// ends once the exec closed the other end
		close(fds[1]);
		(void)read(fds[0],&byte,1);
		_exit(7);
	}
	if(pid<0)return 2;
	execv(args[0],args);
	return 3;
}

static bool refused(pid_t pid){
	if(!pid)_exit(1);
	if(pid>0)waitpid(pid,NULL,__WALL);
	return pid==-EINVAL||(pid==-1&&errno==EINVAL);
}

static int clone_signal_range(void){
	if(!refused(clone_with(0,65))||!refused(clone_with(0,0x100|SIGCHLD)))return 1;
	if(!refused(clone_with(SIGCHLD,0))||!refused(clone_with(SIGCHLD,SIGCHLD)))return 2;
	if(!refused(clone_with(CLONE_VM|CLONE_SIGHAND|CLONE_THREAD,SIGCHLD)))return 3;
	return refused((pid_t)syscall(SYS_clone,65,0,0,0,0,0))?0:4;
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
	if(pid<0||waitpid(pid,&status,__WALL)!=pid||!exited(status,7))return 2;
	pause_ms(50);
	if(told_stops)return 3;
	if(!(pid=clone_silent())){
		execv(args[0],args);
		_exit(8);
	}
	return told_of(pid,CLD_EXITED,0)&&waitpid(pid,NULL,0)==pid?0:4;
}

// its stops and continues are told by SIGCHLD all the same
static int told_silent_stop(void){
	pid_t pid;
	if(!tell(0))return 1;
	if(!(pid=clone_silent()))stay();
	if(pid<0||kill(pid,SIGSTOP)||!told_of(pid,CLD_STOPPED,SIGSTOP))return 2;
	if(kill(pid,SIGCONT)||!told_of(pid,CLD_CONTINUED,SIGCONT))return 3;
	told_stops=0;
	if(kill(pid,SIGKILL)||waitpid(pid,NULL,__WALL)!=pid)return 4;
	pause_ms(50);
	return told_stops?5:0;
}

static void*stay_thread(void*arg){
	(void)write(*(int*)arg,"r",1);
	stay();
}

// a process of several threads is told of once, as its first one
static int told_threads_stop(void){
	int fds[2];
	char byte;
	pid_t pid;
	if(pipe(fds)||!tell(0))return 1;
	if(!(pid=fork())){
		pthread_t t;
		for(unsigned i=0;i<3;i++)if(pthread_create(&t,NULL,stay_thread,&fds[1]))_exit(7);
		stay();
	}
	for(unsigned i=0;i<3;i++)if(read(fds[0],&byte,1)!=1)return 2;
	if(kill(pid,SIGSTOP)||!told_of(pid,CLD_STOPPED,SIGSTOP))return 3;
	pause_ms(50);
	if(told_stops!=1)return 4;
	if(kill(pid,SIGCONT)||!told_of(pid,CLD_CONTINUED,SIGCONT))return 5;
	pause_ms(50);
	return told_stops==2?0:6;
}

static noreturn void*beat_thread(void*arg){
	pause_ms(ASLEEP_MS);
	for(;;){
		(void)write(*(int*)arg,"b",1);
		pause_ms(20);
	}
}

static bool beats(int fd){
	char bytes[256];
	struct pollfd event={.fd=fd,.events=POLLIN};
	pause_ms(100);
	while(poll(&event,1,0)==1)if(read(fd,bytes,sizeof(bytes))<=0)return false;
	return poll(&event,1,1000)==1;
}

// the thread that stopped is not the first, which ended
static int told_thread_continue(void){
	int fds[2];
	pid_t pid;
	if(pipe(fds)||!tell(0))return 1;
	if(!(pid=fork())){
		pthread_t t;
		if(pthread_create(&t,NULL,beat_thread,&fds[1]))_exit(7);
		pthread_exit(NULL);
	}
	close(fds[1]);
	pause_ms(ASLEEP_MS);
	if(!beats(fds[0]))return 2;
	if(kill(pid,SIGSTOP)||!told_of(pid,CLD_STOPPED,SIGSTOP)||beats(fds[0]))return 3;
	if(kill(pid,SIGCONT)||!told_of(pid,CLD_CONTINUED,SIGCONT)||!beats(fds[0]))return 4;
	return told_stops==2?0:5;
}

static int vfork_child(void*arg){
	(void)arg;
	return 7;
}

// one that ran on the memory of its parent, asleep until it ended
static int told_vfork(void){
	static char stack[65536] __attribute__((aligned(16)));
	int status=0;
	pid_t pid;
	if(!tell(0))return 1;
	pid=__clone(vfork_child,stack+sizeof(stack),CLONE_VM|CLONE_VFORK|SIGCHLD,NULL,NULL,NULL,NULL);
	if(pid<=0||!told_of(pid,CLD_EXITED,7)||told_stops!=1)return 2;
	return waitpid(pid,&status,0)==pid&&exited(status,7)?0:3;
}

static bool waits(pid_t pid,int options,bool found){
	siginfo_t info={0};
	pid_t got=waitpid(pid,NULL,options|WNOHANG);
	if(found?got!=0:got!=-1||errno!=ECHILD)return false;
	int r=waitid(P_PID,(id_t)pid,&info,options|WNOHANG|WEXITED);
	return found?!r&&!info.si_pid:r==-1&&errno==ECHILD;
}

// __WCLONE is for children with no SIGCHLD at their end alone, and __WALL for all
static int wait_clone(void){
	int status=0;
	pid_t plain,silent;
	if(!(plain=fork()))stay();
	if((silent=clone_silent())<0)return 1;
	if(!silent)stay();
	if(!waits(plain,0,true)||!waits(plain,(int)__WCLONE,false)||!waits(plain,__WALL,true))return 2;
	if(!waits(silent,0,false)||!waits(silent,(int)__WCLONE,true)||!waits(silent,__WALL,true))return 3;
	kill(silent,SIGKILL);
	if(waitpid(-1,&status,(int)__WCLONE)!=silent||!WIFSIGNALED(status))return 4;
	kill(plain,SIGKILL);
	return waitpid(-1,&status,0)==plain&&WIFSIGNALED(status)?0:5;
}

typedef struct thread_fork{
	pid_t main_child,own_child;
	int failed;
}thread_fork;

static void*fork_and_wait(void*arg){
	thread_fork*s=arg;
	if(!(s->own_child=fork()))stay();
	if(!waits(s->main_child,__WNOTHREAD,false)||!waits(s->main_child,0,true))s->failed=3;
	else if(!waits(s->own_child,__WNOTHREAD,true))s->failed=4;
	return NULL;
}

// __WNOTHREAD is for the children of the thread itself, and of those that ended before it
static int wait_nothread(void){
	thread_fork s={0};
	pthread_t t;
	uint64_t end;
	if(!(s.main_child=fork()))stay();
	if(!waits(s.main_child,__WNOTHREAD,true))return 1;
	if(pthread_create(&t,NULL,fork_and_wait,&s)||pthread_join(t,NULL))return 2;
	if(s.failed)return s.failed;
	// joined a moment before it ends
	for(end=now_ms()+3000;!waits(s.own_child,__WNOTHREAD,true);pause_ms(5))if(now_ms()>=end)return 5;
	return 0;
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
	if(info.ssi_pid!=(uint32_t)pid||info.ssi_code!=CLD_EXITED||info.ssi_status!=7)_exit(4);
	if(info.ssi_uid!=getuid())_exit(5);
	if(!(pid=fork()))stay();
	if(kill(pid,SIGSTOP)||read(fd,&info,sizeof(info))!=sizeof(info))_exit(6);
	if(info.ssi_pid!=(uint32_t)pid||info.ssi_code!=CLD_STOPPED||info.ssi_status!=SIGSTOP)_exit(7);
	kill(pid,SIGKILL);
	_exit(info.ssi_uid==getuid()?0:8);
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
	run(stop_again,"a child stops again a thousand times without coming back to its program");
	run(wait_thread_ended,"a sleeping wait sees a child stop and continue whose first thread ended");
	run(wait_thread_other,"a sleeping wait sees a child stop and continue in another than its first thread");
	run(wait_ended_continue,"a child that continued and then ended is told of as ended");
	run(wait_ended_pause,"a wait for no more than a stop or continue ends with the child");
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
	run(told_silent_stop,"SIGCHLD tells that a child cloned with no exit signal stopped or continued");
	run(told_signal,"a child cloned with another exit signal ends with that and not with SIGCHLD");
	run(told_signal_exec,"a child cloned with another exit signal ends with SIGCHLD once its parent ran exec");
	run(clone_signal_range,"clone and clone3 take an exit signal only where and as far as there are any");
	run(told_threads_stop,"SIGCHLD tells once that a child of several threads stopped or continued");
	run(told_thread_continue,"SIGCONT continues a process whose first thread is not the one that stopped");
	run(told_vfork,"SIGCHLD tells a child that ended on the memory of its parent");
	run(told_namespace,"SIGCHLD has the number of a child in the namespace of its parent");
	run(wait_clone,"__WCLONE and __WALL choose children by how their end is told");
	run(wait_nothread,"__WNOTHREAD is for the children of the thread itself");
	run(wait_quiet,"a wait for a child does not run until the child ends");
}

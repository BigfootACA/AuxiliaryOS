/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Namespace syscalls and the compatibility views of the same objects.
 */
#include<tests/wait.h>
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/nsfs.h>
#include<sched.h>
#include<signal.h>
#include<stdio.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/mount.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/shm.h>
#include<sys/stat.h>
#include<sys/timerfd.h>
#include<sys/wait.h>
#include<syscall.h>
#include<sys/syscall.h>
#include<time.h>
#include<unistd.h>
#include<pthread.h>
#include<poll.h>

extern void ktest_check(bool ok,const char*what);
extern char**environ;
#define check ktest_check
extern int __clone(
	int(*fn)(void*),void*stack,uintn_t flags,void*arg,
	int*parent_tid,void*tls,int*child_tid
);

#define IPC_KEY 0x4e534354
#define SYS_SCHED_SETAFFINITY SYS_sched_setaffinity
#define SYS_SCHED_GETAFFINITY SYS_sched_getaffinity
#define SYS_GETCPU SYS_getcpu
#define SYS_GETDENTS64 SYS_getdents64
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif
#ifndef SYS_GETDENTS64
#define SYS_GETDENTS64 61
#endif
#ifndef SYS_CLOCK_NANOSLEEP
#define SYS_CLOCK_NANOSLEEP 115
#endif
#ifndef SYS_SETITIMER
#define SYS_SETITIMER 103
#endif

static int read_file(const char*path,char*buf,size_t len);

static long long proc_stat_field(const char*text,unsigned wanted){
	const char*cursor,*end;
	char*after;
	if(!text||wanted<4||wanted>52||(end=strrchr(text,')'))==NULL||
		end[1]!=' '||!end[2]||end[3]!=' ')return -1;
	cursor=end+4;
	for(unsigned field=4;field<=52;field++){
		while(*cursor==' ')cursor++;
		if(!*cursor||*cursor=='\n')return -1;
		errno=0;
		long long value=strtoll(cursor,&after,10);
		if(errno||after==cursor||(*after&&*after!=' '&&*after!='\n'))return -1;
		if(field==wanted)return value;
		cursor=after;
	}
	return -1;
}

static int uptime_centiseconds(const char*path,long long*out){
	char text[128],*after;
	long long seconds,fraction=0;
	unsigned digits=0;
	if(!out||read_file(path,text,sizeof(text))!=0)return -1;
	errno=0;
	seconds=strtoll(text,&after,10);
	if(errno||after==text||*after!='.')return -1;
	after++;
	while(*after>='0'&&*after<='9'&&digits<2){
		fraction=fraction*10+(*after-'0');
		after++,digits++;
	}
	if(!digits)return -1;
	while(digits<2){
		fraction*=10;
		digits++;
	}
	if(seconds<0||seconds>92233720368547758LL)return -1;
	*out=seconds*100+fraction;
	return 0;
}

static volatile sig_atomic_t time_alarm_seen;

struct time_interval{
	struct{
		int64_t tv_sec;
		int64_t tv_usec;
	}it_interval,it_value;
};

static void time_alarm_handler(int signal){
	(void)signal;
	time_alarm_seen=1;
}

int ktest_time_ns_absolute_sleep(void){
	static const char offsets[]="monotonic 100 0\n";
	struct sigaction action={
		.sa_handler=time_alarm_handler,
		.sa_flags=0,
	};
	struct timespec parent_time,child_time,target,started,finished,pause={.tv_nsec=100000000};
	struct time_interval timer={0};
	bool reaped=false;
	int fd,status=0;
	pid_t pid;
	if(clock_gettime(CLOCK_MONOTONIC,&parent_time))return 2;
	if(unshare(CLONE_NEWTIME))return 3;
	if((fd=open("/proc/self/timens_offsets",O_WRONLY))<0)return 4;
	if(write(fd,offsets,sizeof(offsets)-1)!=(ssize_t)(sizeof(offsets)-1)){
		close(fd);
		return 5;
	}
	close(fd);
	sigemptyset(&action.sa_mask);
	pid=fork();
	if(pid==0){
		time_alarm_seen=0;
		if(sigaction(SIGALRM,&action,NULL))_exit(10);
		timer.it_value.tv_sec=10;
		if(syscall(SYS_SETITIMER,0,(uintn_t)&timer,0,0,0,0))_exit(14);
		if(clock_gettime(CLOCK_MONOTONIC,&child_time))_exit(11);
		if(child_time.tv_sec<parent_time.tv_sec+99)_exit(17);
		started=child_time;
		target=child_time;
		target.tv_nsec+=10000000;
		if(target.tv_nsec>=1000000000L)target.tv_sec++,target.tv_nsec-=1000000000L;
		if(syscall(SYS_CLOCK_NANOSLEEP,CLOCK_MONOTONIC,TIMER_ABSTIME,
			(uintn_t)&target,0,0,0))_exit(time_alarm_seen?12:13);
		if(clock_gettime(CLOCK_MONOTONIC,&finished))_exit(15);
		int64_t elapsed=(finished.tv_sec-started.tv_sec)*1000+
			(finished.tv_nsec-started.tv_nsec)/1000000;
		if(elapsed<5||elapsed>10000)_exit(16);
		timer.it_value.tv_sec=0;
		(void)syscall(SYS_SETITIMER,0,(uintn_t)&timer,0,0,0,0);
		_exit(0);
	}
	if(pid<0)return 6;
	for(unsigned i=0;i<120;i++){
		pid_t done=waitpid(pid,&status,WNOHANG);
		if(done==pid){
			reaped=true;
			break;
		}
		if(done<0)return 7;
		nanosleep(&pause,NULL);
	}
	if(!reaped){
		kill(pid,SIGKILL);
		for(unsigned i=0;i<200;i++){
			pid_t done=waitpid(pid,&status,WNOHANG);
			if(done==pid||done<0)break;
			nanosleep(&pause,NULL);
		}
		return 8;
	}
	if(!WIFEXITED(status)||WEXITSTATUS(status)){
		return 8;
	}
	return 0;
}

static int read_pipe(int fd,char c){
	return read(fd,&c,1)==1;
}

static int write_pipe(int fd,char c){
	return write(fd,&c,1)==1;
}

static volatile int time_thread_ok;
static time_t time_thread_limit;

static void*time_thread_main(void*arg){
	struct timespec now;
	(void)arg;
	time_thread_ok=clock_gettime(CLOCK_MONOTONIC,&now)==0&&
		now.tv_sec<time_thread_limit;
	return NULL;
}

static void test_uts_isolation(void){
	int sync[2],back[2];
	pid_t pid;
	char before[65],after[65],other[65];
	int status;
	check(gethostname(before,sizeof(before))==0,"uts: initial host name");
	if(pipe(sync)||pipe(back))return;
	pid=fork();
	if(pid==0){
		close(sync[0]);close(back[1]);
		if(unshare(CLONE_NEWUTS))_exit(10);
		if(sethostname("ns-uts",6))_exit(11);
		if(!write_pipe(sync[1],'r'))_exit(12);
		if(!read_pipe(back[0],'r'))_exit(13);
		_exit(gethostname(other,sizeof(other))||strcmp(other,"ns-uts")?14:0);
	}
	close(sync[1]);close(back[0]);
	check(read_pipe(sync[0],'r'),"uts: child unshared");
	check(gethostname(after,sizeof(after))==0&&!strcmp(before,after),
		"uts: parent name is unchanged");
	(void)write_pipe(back[1],'r');
	check(waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"uts: child sees its own name");
	close(back[1]);close(sync[0]);
}

static void test_ipc_isolation(void){
	int fds[2],status,parent_id,child_id=-1;
	char*parent_mem;
	int idpipe[2],sent=-1;
	pid_t pid;
	if(pipe(fds)||pipe(idpipe))return;
	parent_id=shmget(IPC_KEY,4096,IPC_CREAT|0600);
	check(parent_id>=0,"ipc: parent segment");
	if(parent_id<0)return;
	parent_mem=shmat(parent_id,NULL,0);
	check(parent_mem!=(void*)-1,"ipc: parent attaches its segment");
	if(parent_mem==(void*)-1)return;
	parent_mem[0]='P';
	pid=fork();
	if(pid==0){
		char*child_mem;
		close(fds[0]);close(idpipe[0]);
		if(unshare(CLONE_NEWIPC))_exit(20);
		child_id=shmget(IPC_KEY,4096,IPC_CREAT|0600);
		if(child_id<0)_exit(21);
		child_mem=shmat(child_id,NULL,0);
		if(child_mem==(void*)-1)_exit(22);
		child_mem[0]='C';
		if(write(idpipe[1],&child_id,sizeof(child_id))!=sizeof(child_id))_exit(22);
		if(!write_pipe(fds[1],'r'))_exit(22);
		if(shmdt(child_mem))_exit(23);
		_exit(shmctl(child_id,IPC_RMID,NULL)?24:0);
	}
	close(fds[1]);close(idpipe[1]);
	if(read(idpipe[0],&sent,sizeof(sent))!=sizeof(sent))sent=-1;
	close(idpipe[0]);
	child_id=sent;
	if(!read_pipe(fds[0],'r'))child_id=-1;
	check(child_id>=0,"ipc: independent segment in the child namespace");
	check(parent_mem[0]=='P',"ipc: child writes do not reach the parent segment");
	check(shmget(IPC_KEY,4096,0600)==parent_id,"ipc: parent lookup is private");
	(void)write_pipe(fds[0],'r');
	close(fds[0]);
	check(waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"ipc: child namespace tear down");
	check(shmdt(parent_mem)==0,"ipc: parent detaches its segment");
	check(shmctl(parent_id,IPC_RMID,NULL)==0,"ipc: parent segment removed");
}

static void test_pidfd(void){
	int ready[2],pidfd,status;
	struct pollfd pfd={0};
	pid_t pid;
	if(pipe(ready))return;
	pid=fork();
	if(pid==0){
		close(ready[0]);
		if(!write_pipe(ready[1],'r'))_exit(1);
		for(;;)pause();
	}
	close(ready[1]);
	check(pid>0&&read_pipe(ready[0],'r'),"pidfd: child is running");
	close(ready[0]);
	pidfd=(int)syscall(SYS_pidfd_open,(uintn_t)pid,0);
	check(pidfd>=0,"pidfd: open pins the process");
	if(pidfd>=0){
		pfd.fd=pidfd,pfd.events=POLLIN;
		check(poll(&pfd,1,0)==0&&!pfd.revents,
			"pidfd: live process is not readable");
		check(syscall(SYS_pidfd_send_signal,(uintn_t)pidfd,SIGTERM,0,0)==0,
			"pidfd: send a signal by handle");
		check(waitpid(pid,&status,0)==pid&&WIFSIGNALED(status)&&
			WTERMSIG(status)==SIGTERM,"pidfd: signaled process exits");
		pfd.revents=0;
		check(poll(&pfd,1,0)==1&&(pfd.revents&POLLIN),
			"pidfd: exited process becomes readable");
		close(pidfd);
	}else (void)kill(pid,9);
}

static void test_waitid(void){
	int fds[2],ready[2],pidfd,parent_fd,status;
	siginfo_t si;
	pid_t pid, parent, reaped;
	parent=getppid();
	if(pipe(fds))return;
	parent_fd=(int)syscall(SYS_pidfd_open,(uintn_t)parent,0);
	check(waitid(99,0,&si,0x04000000|WEXITED)==-1&&errno==EINVAL,
		"waitid: bad options win over an unknown selector");
	check(waitid(P_PIDFD,fds[0],&si,0x04000000|WEXITED)==-1&&errno==EINVAL,
		"waitid: bad options win over a descriptor lookup");
	check(waitid(P_PIDFD,fds[0],&si,0)==-1&&errno==EINVAL,
		"waitid: missing event bits win over a descriptor lookup");
	check(waitid(99,0,&si,WEXITED)==-1&&errno==EINVAL,
		"waitid: unknown selector is EINVAL");
	check(waitid(P_PID,0,&si,WEXITED)==-1&&errno==EINVAL,
		"waitid: non-positive P_PID is EINVAL");
	check(waitid(P_PGID,-1,&si,WEXITED)==-1&&errno==EINVAL,
		"waitid: negative P_PGID is EINVAL");
	check(waitid(P_PIDFD,-1,&si,WEXITED)==-1&&errno==EINVAL,
		"waitid: negative P_PIDFD is EINVAL");
	check(waitid(P_PIDFD,0x7fffffff,&si,WEXITED)==-1&&errno==EBADF,
		"waitid: a bad pidfd is EBADF");
	check(waitid(P_PIDFD,fds[0],&si,WEXITED)==-1&&errno==EBADF,
		"waitid: a non-pidfd descriptor is EBADF");
	if(parent_fd>=0)check(waitid(P_PIDFD,parent_fd,&si,WEXITED)==-1&&
		errno==ECHILD,"waitid: a non-child pidfd is ECHILD");
	else check(false,"waitid: open the parent pidfd");
	if(parent_fd>=0)close(parent_fd);
	close(fds[0]);
	close(fds[1]);
	if(pipe(ready))return;
	pid=fork();
	if(pid==0){
		close(ready[0]);
		if(!write_pipe(ready[1],'r'))_exit(1);
		_exit(7);
	}
	close(ready[1]);
	check(pid>0&&read_pipe(ready[0],'r'),"waitid: child exits");
	close(ready[0]);
	pidfd=(int)syscall(SYS_pidfd_open,(uintn_t)pid,0);
	check(pidfd>=0,"waitid: pidfd pins the child");
	if(pidfd>=0){
		memzero(&si,sizeof(si));
		check(waitid(P_PIDFD,pidfd,&si,WEXITED|WNOWAIT)==0,
			"waitid: P_PIDFD reports an exited child");
		check(si.si_signo==SIGCHLD&&si.si_code==CLD_EXITED&&
			si.si_pid==pid&&si.si_status==7,
			"waitid: siginfo carries the exit status");
		check(waitid(P_PIDFD,pidfd,&si,WEXITED)==0&&
			si.si_status==7,
			"waitid: WNOWAIT leaves the child waitable");
		check(waitid(P_PIDFD,pidfd,&si,WEXITED)==-1&&errno==ECHILD,
			"waitid: a reaped pidfd target is gone");
		close(pidfd);
	}
	pid=fork();
	if(pid==0){
		raise(SIGSTOP);
		_exit(0);
	}
	check(pid>0&&waitid(P_PID,pid,&si,WSTOPPED)==0&&
		si.si_code==CLD_STOPPED&&si.si_status==SIGSTOP,
		"waitid: WSTOPPED reports a job-control stop");
	check(kill(pid,SIGCONT)==0,"waitid: continue the stopped child");
	check(waitid(P_PID,pid,&si,WCONTINUED)==0&&
		si.si_code==CLD_CONTINUED,"waitid: WCONTINUED reports SIGCONT");
	check(waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"waitid: continued child reaped");

	if(pipe(ready))return;
	pid=fork();
	if(pid==0){
		close(ready[0]);
		if(!write_pipe(ready[1],'r'))_exit(1);
		for(;;)pause();
	}
	if(pid>0){
		close(ready[1]);
		check(read_pipe(ready[0],'r'),"waitid: live child is ready");
		close(ready[0]);
		while ((reaped = waitpid(-1, NULL, WNOHANG)) > 0)
			(void)reaped;
		memzero(&si,sizeof(si));
		si.si_signo=0x7f;
		check(waitid(P_ALL,0,&si,WEXITED|WNOHANG)==0&&
			si.si_signo==0,"waitid: P_ALL accepts a zero id");
		check(waitid(P_PID,pid,&si,WEXITED|WNOHANG)==0&&
			si.si_signo==0&&si.si_code==0,
			"waitid: WNOHANG clears siginfo with no event");
		(void)kill(pid,9);
		(void)waitpid(pid,&status,0);
	}else close(ready[0]),close(ready[1]);

	check(waitid(P_ALL,0,&si,WEXITED|WNOHANG)==-1&&errno==ECHILD,
		"waitid: P_ALL with no children is ECHILD");
	check(waitid(P_ALL,0,&si,WEXITED|__WNOTHREAD)==-1&&errno==ECHILD,
		"waitid: __WNOTHREAD is accepted");
	check(waitid(P_ALL,0,&si,WEXITED|__WALL)==-1&&errno==ECHILD,
		"waitid: __WALL is accepted");
	check(waitid(P_ALL,0,&si,WEXITED|__WCLONE)==-1&&errno==ECHILD,
		"waitid: __WCLONE is accepted");
	check(waitid(P_PID,parent,&si,WEXITED)==-1&&errno==ECHILD,
		"waitid: a non-child is ECHILD");
}

static bool wait_transition_read(int fd,char expected){
	char value;

	return read(fd,&value,1)==1&&value==expected;
}

static bool wait_transition_pin(int cpu){
	cpu_set_t mask;
	unsigned int current=CPU_SETSIZE;

	CPU_ZERO(&mask);
	CPU_SET(cpu,&mask);
	return syscall(SYS_SCHED_SETAFFINITY,0,sizeof(mask),(uintn_t)&mask,0,0,0)==0&&
		syscall(SYS_GETCPU,(uintn_t)&current,0,0,0,0,0)==0&&current==(unsigned int)cpu;
}

static bool wait_transition_event(
	pid_t pid,int options,int code,int signal,const char*what
){
	siginfo_t info;
	bool ok;

	memset(&info,0x7f,sizeof(info));
	ok=waitid(P_PID,pid,&info,options)==0;
	if(code)ok=ok&&info.si_signo==SIGCHLD&&info.si_pid==pid&&
		info.si_uid==getuid()&&info.si_code==code&&info.si_status==signal;
	else ok=ok&&!info.si_signo&&!info.si_pid&&!info.si_code&&!info.si_status;
	check(ok,what);
	return ok;
}

static bool wait_transition_command(int fd,char command){
	bool ok=write_pipe(fd,command);

	check(ok,"wait status: send the next child command");
	return ok;
}

static bool wait_transition_resume(pid_t pid,int fd){
	bool ok=kill(pid,SIGCONT)==0&&wait_transition_read(fd,'c');

	check(ok,"wait status: child acknowledges its continuation");
	return ok;
}

static void wait_transition_sequence(int child_cpu){
	int command[2],ready[2],status;
	int events=WSTOPPED|WCONTINUED;
	pid_t pid,result;
	bool ok;

	if(pipe(command)){
		check(false,"wait status: create command pipe");
		return;
	}
	if(pipe(ready)){
		close(command[0]);close(command[1]);
		check(false,"wait status: create acknowledgment pipe");
		return;
	}
	pid=fork();
	if(pid==0){
		close(command[1]);close(ready[0]);
		if(!wait_transition_pin(child_cpu)||!write_pipe(ready[1],'r'))_exit(1);
		for(unsigned int cycle=0;cycle<3;cycle++){
			if(!wait_transition_read(command[0],'s'))_exit(2);
			if(raise(SIGSTOP)||!write_pipe(ready[1],'c'))_exit(3);
		}
		_exit(wait_transition_read(command[0],'x')?23:4);
	}
	close(command[0]);close(ready[1]);
	ok=pid>0&&wait_transition_read(ready[0],'r');
	check(ok,"wait status: child pinned and ready");
	if(!ok)goto cleanup;
	if(!wait_transition_command(command[1],'s'))goto cleanup;
	if(!wait_transition_event(pid,events|WNOWAIT,CLD_STOPPED,SIGSTOP,
		"waitid: combined WNOWAIT reports the first stop"))goto cleanup;
	if(!wait_transition_event(pid,events|WNOWAIT,CLD_STOPPED,SIGSTOP,
		"waitid: WNOWAIT preserves the first stop"))goto cleanup;
	result=waitpid(pid,&status,WUNTRACED|WCONTINUED|WNOHANG);
	ok=result==pid&&WIFSTOPPED(status)&&WSTOPSIG(status)==SIGSTOP;
	check(ok,"wait4: consumes a stop peeked by waitid");
	if(!ok)goto cleanup;
	if(!wait_transition_event(pid,events|WNOHANG,0,0,
		"waitid: wait4 consumed the stop exactly once"))goto cleanup;
	if(!wait_transition_resume(pid,ready[0]))goto cleanup;
	if(!wait_transition_event(pid,events|WNOWAIT,CLD_CONTINUED,SIGCONT,
		"waitid: combined WNOWAIT reports a normal continuation"))goto cleanup;
	if(!wait_transition_event(pid,events|WNOWAIT,CLD_CONTINUED,SIGCONT,
		"waitid: WNOWAIT preserves a normal continuation"))goto cleanup;
	result=waitpid(pid,&status,WCONTINUED|WNOHANG);
	ok=result==pid&&WIFCONTINUED(status);
	check(ok,"wait4: consumes a continuation peeked by waitid");
	if(!ok)goto cleanup;
	if(!wait_transition_event(pid,events|WNOHANG,0,0,
		"waitid: wait4 consumed the continuation exactly once"))goto cleanup;
	if(!wait_transition_command(command[1],'s'))goto cleanup;
	if(!wait_transition_event(pid,events,CLD_STOPPED,SIGSTOP,
		"waitid: consumes the second stop"))goto cleanup;
	check(waitpid(pid,&status,WUNTRACED|WNOHANG)==0,
		"wait4: waitid consumed the second stop exactly once");
	if(!wait_transition_resume(pid,ready[0]))goto cleanup;
	if(!wait_transition_event(pid,WCONTINUED|WNOWAIT,CLD_CONTINUED,SIGCONT,
		"waitid: leave an old continuation unconsumed"))goto cleanup;
	if(!wait_transition_command(command[1],'s'))goto cleanup;
	if(!wait_transition_event(pid,WSTOPPED|WNOWAIT,CLD_STOPPED,SIGSTOP,
		"waitid: synchronize the fresh stop without consuming it"))goto cleanup;
	if(!wait_transition_event(pid,WCONTINUED|WNOWAIT|WNOHANG,0,0,
		"waitid: fresh stop discards the older continuation"))goto cleanup;
	if(!wait_transition_event(pid,events|WNOWAIT,CLD_STOPPED,SIGSTOP,
		"waitid: fresh stop supersedes the old continuation"))goto cleanup;
	if(!wait_transition_event(pid,events|WNOWAIT,CLD_STOPPED,SIGSTOP,
		"waitid: fresh stop remains consumable after repeated peeks"))goto cleanup;
	if(!wait_transition_event(pid,events,CLD_STOPPED,SIGSTOP,
		"waitid: consume the fresh stop after WNOWAIT"))goto cleanup;
	ok=waitpid(pid,&status,WUNTRACED|WCONTINUED|WNOHANG)==0;
	check(ok,"wait4: no stale continuation after the fresh stop");
	if(!ok)goto cleanup;
	if(!wait_transition_event(pid,events|WNOWAIT|WNOHANG,0,0,
		"waitid: no stale continuation after consuming the fresh stop"))goto cleanup;
	if(!wait_transition_resume(pid,ready[0]))goto cleanup;
	if(!wait_transition_event(pid,events|WNOWAIT,CLD_CONTINUED,SIGCONT,
		"waitid: fresh continuation has the correct siginfo"))goto cleanup;
	if(!wait_transition_event(pid,events,CLD_CONTINUED,SIGCONT,
		"waitid: consume the fresh continuation after WNOWAIT"))goto cleanup;
	check(waitpid(pid,&status,WCONTINUED|WNOHANG)==0,
		"wait4: waitid consumed the fresh continuation exactly once");
	if(!wait_transition_event(pid,events|WNOHANG,0,0,
		"waitid: normal continuation is reported exactly once"))goto cleanup;
	if(!wait_transition_command(command[1],'x'))goto cleanup;
	result=waitpid(pid,&status,0);
	check(result==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==23,
		"wait4: transition child exits and is reaped");
	if(result==pid)pid=0;
cleanup:
	if(pid>0){
		kill(pid,SIGKILL);
		while(waitpid(pid,&status,0)<0&&errno==EINTR);
	}
	close(command[1]);close(ready[0]);
}

static void test_waitid_transitions(void){
	cpu_set_t saved={0};
	int primary=-1,secondary=-1;
	bool ok=syscall(SYS_SCHED_GETAFFINITY,0,sizeof(saved),(uintn_t)&saved,0,0,0)>0;

	check(ok,"wait status: read the parent CPU affinity");
	if(!ok)return;
	for(int cpu=0;cpu<CPU_SETSIZE;cpu++)if(CPU_ISSET(cpu,&saved)){
		if(primary<0)primary=cpu;
		else{secondary=cpu;break;}
	}
	check(primary>=0,"wait status: select an allowed CPU");
	if(primary<0)return;
	ok=wait_transition_pin(primary);
	check(ok,"wait status: pin the parent CPU");
	if(ok){
		printf("ktest: wait status same CPU %d\n",primary);
		wait_transition_sequence(primary);
		if(secondary>=0){
			printf("ktest: wait status cross CPU parent %d child %d\n",
				primary,secondary);
			wait_transition_sequence(secondary);
		}
	}
	check(syscall(SYS_SCHED_SETAFFINITY,0,sizeof(saved),(uintn_t)&saved,0,0,0)==0,
		"wait status: restore the parent CPU affinity");
}

static void test_nsfs(void){
	int fd,restore;
	uint64_t id;
	struct stat st;
	struct mnt_ns_info info;
	char target[64];
	ssize_t len;
	check((fd=open("/proc/self/ns/uts",O_RDONLY))>=0,"nsfs: open uts link");
	if(fd<0)return;
	check(fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&(st.st_mode&0777)==0444&&st.st_size==0,
		"nsfs: handle is a zero length regular inode");
	check(st.st_ino!=0,"nsfs: namespace inode is distinct");
	check(ioctl(fd,NS_GET_NSTYPE)==CLONE_NEWUTS,"nsfs: NS_GET_NSTYPE");
	close(fd);
	len=readlink("/proc/self/ns/uts",target,sizeof(target)-1);
	if(len>0)target[len]=0;
	check(len>5&&!strncmp(target,"uts:[",5)&&target[len-1]==']',
		"proc: magic link names the namespace inode");
	check((restore=open("/proc/self/ns/uts",O_RDONLY))>=0,"nsfs: pin current namespace");
	if(restore>=0){
		check(ioctl(restore,NS_MNT_GET_INFO,&info)<0,"nsfs: mnt ioctl rejects uts");
		close(restore);
	}
	check((fd=open("/proc/self/ns/mnt",O_RDONLY))>=0,"nsfs: open mount namespace");
	if(fd>=0){
		check(ioctl(fd,NS_GET_NSTYPE)==CLONE_NEWNS,"nsfs: mount namespace type");
		check(ioctl(fd,NS_MNT_GET_INFO,&info)==0&&info.size==sizeof(info)&&
			info.nr_mounts>0,"nsfs: mount namespace inventory");
		check(ioctl(fd,NS_GET_MNTNS_ID,&id)==0&&id!=0,
			"nsfs: mount namespace identifier");
		close(fd);
	}
}

static void test_setns(void){
	int sync[2],back[2],nsfd,restore,status;
	char name[65];
	pid_t pid;
	if(pipe(sync)||pipe(back))return;
	restore=open("/proc/self/ns/uts",O_RDONLY);
	if(restore<0)return;
	pid=fork();
	if(pid==0){
		close(sync[0]);close(back[1]);
		if(unshare(CLONE_NEWUTS)|sethostname("ns-set",6))_exit(30);
		if(!write_pipe(sync[1],'r'))_exit(31);
		if(!read_pipe(back[0],'r'))_exit(32);
		_exit(0);
	}
	close(sync[1]);close(back[0]);
	if(!read_pipe(sync[0],'r')){
		kill(pid,9);
		goto out;
	}
	{
		char path[64];
		snprintf(path,sizeof(path),"/proc/%d/ns/uts",(int)pid);
		nsfd=open(path,O_RDONLY);
	}
	check(nsfd>=0&&setns(nsfd,CLONE_NEWUTS)==0,"setns: enter child uts");
	if(nsfd>=0)close(nsfd);
	check(gethostname(name,sizeof(name))==0&&!strcmp(name,"ns-set"),
		"setns: uname follows the installed namespace");
	(void)write_pipe(back[1],'r');
	close(back[1]);
	check(waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"setns: target exits after the handle pinned it");
	check(setns(restore,CLONE_NEWUTS)==0,"setns: restore initial namespace");
	out:
	close(restore);close(sync[0]);close(back[1]);
}

static void test_unsupported_namespaces(void){
	check(unshare(CLONE_NEWUSER)<0&&errno==EINVAL,
		"ns: user namespaces require mapped credentials");
	check(unshare(CLONE_NEWNET)<0&&errno==EINVAL,
		"ns: an unimplemented network namespace is rejected");
}

static void test_namespace_capabilities(void){
	int fds[5]={-1,-1,-1,-1,-1},status;
	static const int types[5]={
		CLONE_NEWNS,CLONE_NEWUTS,CLONE_NEWIPC,CLONE_NEWPID,CLONE_NEWCGROUP
	};
	static const char*paths[5]={
		"/proc/self/ns/mnt","/proc/self/ns/uts","/proc/self/ns/ipc",
		"/proc/self/ns/pid","/proc/self/ns/cgroup"
	};
	pid_t pid=fork();
	if(pid==0){
		for(unsigned i=0;i<ARRAYLEN(fds);i++)fds[i]=open(paths[i],O_RDONLY);
		if(setuid(65534))_exit(1);
		for(unsigned i=0;i<ARRAYLEN(types);i++){
			if(unshare(types[i])!=-1||errno!=EPERM)_exit(2);
			if(fds[i]>=0&&(setns(fds[i],types[i])!=-1||errno!=EPERM))_exit(3);
		}
		if(mount("tmpfs","/run","tmpfs",0,NULL)!=-1||errno!=EPERM)_exit(4);
		if(unshare(CLONE_FS))_exit(5);
		_exit(0);
	}
	for(unsigned i=0;i<ARRAYLEN(fds);i++)if(fds[i]>=0)close(fds[i]);
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"ns: capabilities gate namespace creation, entry and mounts");
}

static void test_pid_setns_ancestry(void){
	int parent_ns,active_ns,child_ns,status;
	pid_t outer,inner;
	parent_ns=open("/proc/self/ns/pid",O_RDONLY);
	if(parent_ns<0)return;
	outer=fork();
	if(outer==0){
		if(unshare(CLONE_NEWPID))_exit(1);
		inner=fork();
		if(inner!=0)_exit(inner<0?2:0);
		active_ns=open("/proc/self/ns/pid",O_RDONLY);
		if(active_ns<0)_exit(3);
		if(setns(active_ns,CLONE_NEWPID))_exit(4);
		if(setns(parent_ns,CLONE_NEWPID)!=-1||errno!=EINVAL)_exit(5);
		close(active_ns);
		if(unshare(CLONE_NEWPID))_exit(6);
		child_ns=open("/proc/self/ns/pid_for_children",O_RDONLY);
		if(child_ns<0||setns(child_ns,CLONE_NEWPID))_exit(7);
		close(child_ns);
		_exit(0);
	}
	close(parent_ns);
	check(outer>0&&waitpid(outer,&status,0)==outer&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"pid: setns allows the active namespace or a descendant only");
}

static void test_pid_namespace(void){
	int status,inner_status;
	pid_t pid,inner;
	pid=fork();
	if(pid==0){
		if(unshare(CLONE_NEWPID))_exit(1);
		inner=fork();
		if(inner==0){
			pid_t nested;
			if(getpid()!=1)_exit(2);
			if(getppid()!=0)_exit(3);
			if(kill(getpid(),0))_exit(4);
			if(unshare(CLONE_NEWPID))_exit(5);
			nested=fork();
			if(nested==0){
				if(getpid()!=1)_exit(6);
				if(getppid()!=0)_exit(7);
				_exit(0);
			}
			if(nested<=0)_exit(8);
			if(waitpid(nested,&status,0)!=nested)_exit(9);
			_exit(WIFEXITED(status)&&WEXITSTATUS(status)==0?0:10);
		}
		if(inner<=0)_exit(11);
		if(waitpid(inner,&inner_status,0)!=inner)_exit(12);
		_exit(WIFEXITED(inner_status)&&WEXITSTATUS(inner_status)==0?0:13);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"pid: nested PID 1 namespaces and parent translation");
}

struct test_dirent64{
	uint64_t ino;
	int64_t off;
	unsigned short reclen;
	unsigned char type;
	char name[];
};

static bool dir_has_name(const char*path,const char*name){
	struct test_dirent64*d;
	char buffer[1024];
	long used;
	int fd=open(path,O_RDONLY|O_DIRECTORY);
	if(fd<0)return false;
	while((used=syscall(SYS_GETDENTS64,fd,(uintn_t)buffer,
		sizeof(buffer),0,0,0))>0){
		for(long at=0;at<used;at+=(long)d->reclen){
			d=(struct test_dirent64*)(buffer+at);
			if(!d->reclen)break;
			if(!strcmp(d->name,name)){
				close(fd);
				return true;
			}
		}
	}
	close(fd);
	return false;
}

static bool status_has(const char*path,const char*expected){
	char text[2048];
	return read_file(path,text,sizeof(text))==0&&strstr(text,expected);
}

static void test_procfs_pid_namespace(void){
	static const char first[]="/run/nsproc-pid1";
	static const char second[]="/run/nsproc-pid2";
	static const char first_self[]="/run/nsproc-pid1/self";
	static const char first_status[]="/run/nsproc-pid1/self/status";
	static const char first_init[]="/run/nsproc-pid1/1/status";
	static const char second_self[]="/run/nsproc-pid2/self";
	static const char second_status[]="/run/nsproc-pid2/self/status";
	char target[32];
	int code,status;
	pid_t outer;
	outer=fork();
	if(outer==0){
		pid_t init,leaf;
		if(unshare(CLONE_NEWPID))_exit(1);
		init=fork();
		if(init<0)_exit(2);
		if(init!=0){
			if(waitpid(init,&status,0)!=init||!WIFEXITED(status))_exit(21);
			_exit(WEXITSTATUS(status));
		}
		if(mkdir(first,0755)||mkdir(second,0755))_exit(4);
		if(mount("proc",first,"proc",0,NULL))_exit(5);
		if(!status_has(first_status,"Pid:\t1\n")||
			!status_has(first_status,"Tgid:\t1\n")||
			!status_has(first_status,"PPid:\t0\n"))_exit(6);
		if(unshare(CLONE_NEWPID))_exit(7);
		leaf=fork();
		if(leaf<0)_exit(8);
		if(leaf==0){
			ssize_t used;
			if(mount("proc",second,"proc",0,NULL))_exit(9);
			used=readlink(first_self,target,sizeof(target)-1);
			if(used<0)_exit(10);
			target[used]=0;
			if(strcmp(target,"2"))_exit(11);
			used=readlink(second_self,target,sizeof(target)-1);
			if(used<0)_exit(12);
			target[used]=0;
			if(strcmp(target,"1"))_exit(13);
			if(!status_has(first_status,"Pid:\t2\n")||
				!status_has(first_status,"Tgid:\t2\n")||
				!status_has(first_status,"PPid:\t1\n")||
				!status_has(first_status,"NStgid:\t2\t1\n")||
				!status_has(first_status,"NSpid:\t2\t1\n"))_exit(14);
			if(!status_has(second_status,"Pid:\t1\n")||
				!status_has(second_status,"PPid:\t0\n")||
				!status_has(second_status,"NStgid:\t1\n")||
				!status_has(second_status,"NSpid:\t1\n"))_exit(15);
			if(!status_has(first_init,"Pid:\t1\n")||
				!status_has(first_init,"NStgid:\t1\n"))_exit(16);
			if(!dir_has_name(first,"1")||!dir_has_name(first,"2"))_exit(17);
			if(umount(second))_exit(18);
			_exit(0);
		}
		if(waitpid(leaf,&status,0)!=leaf||!WIFEXITED(status))_exit(19);
		code=WEXITSTATUS(status);
		if(code)_exit(code);
		if(umount(first))_exit(20);
		_exit(0);
	}
	code=outer>0&&waitpid(outer,&status,0)==outer&&WIFEXITED(status)?
		WEXITSTATUS(status):-1;
	if(code)printf("ktest: procfs namespace test stopped at step %d\n",code);
	check(outer>0&&code==0,
		"pid: procfs stays bound to its mount PID namespace");
}

static void test_pid_namespace_init_death(void){
	struct pollfd pfd;
	int ready[2],release[2],gone[2],status;
	pid_t outer;
	char c=0;
	if(pipe(ready)||pipe(release)||pipe(gone))return;
	outer=fork();
	if(outer==0){
		pid_t init;
		close(release[1]);close(gone[0]);
		if(unshare(CLONE_NEWPID))_exit(1);
		init=fork();
		if(init<0)_exit(2);
		if(init==0){
			int workers[2];
			for(unsigned i=0;i<ARRAYLEN(workers);i++){
				workers[i]=fork();
				if(workers[i]==0){
					close(ready[0]);close(release[1]);close(gone[0]);
					if(!write_pipe(ready[1],'R'))_exit(3);
					close(ready[1]);
					(void)read_pipe(release[0],c);
					_exit(0);
				}
				if(workers[i]<0)_exit(4);
			}
			close(ready[1]);close(release[0]);close(gone[1]);
			if(!read_pipe(ready[0],c)||!read_pipe(ready[0],c))_exit(5);
			_exit(0);
		}
		close(ready[0]);close(ready[1]);close(release[0]);close(release[1]);
		close(gone[0]);close(gone[1]);
		if(waitpid(init,&status,0)!=init||!WIFEXITED(status))_exit(6);
		_exit(WEXITSTATUS(status));
	}
	close(ready[0]);close(ready[1]);close(gone[1]);
	check(outer>0&&waitpid(outer,&status,0)==outer&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"pid: init namespace has live descendants");
	pfd=(struct pollfd){.fd=gone[0],.events=POLLIN};
	check(test_wait_poll(&pfd,1,-1)==1&&read(gone[0],&c,1)==0,
		"pid: namespace init death kills descendants");
	if(!(pfd.revents&(POLLIN|POLLHUP))) (void)write(release[1],"RR",2);
	close(gone[0]);
	close(release[0]);close(release[1]);
}

static void*b10_pid_namespace_thread(void*arg){
	(void)arg;
	return NULL;
}

int ktest_pid_orphan_probe(void){
	pid_t outer=fork();
	int status,code;
	if(outer==0){
		pid_t init;
		if(unshare(CLONE_NEWPID))_exit(1);
		init=fork();
		if(init<0)_exit(2);
		if(init==0){
			pthread_t thread;
			if(pthread_create(&thread,NULL,b10_pid_namespace_thread,NULL))_exit(10);
			if(pthread_join(thread,NULL))_exit(11);
			pid_t middle=fork();
			if(middle<0)_exit(3);
			if(middle==0){
				pid_t leaf=fork();
				if(leaf<0)_exit(4);
				if(leaf==0){
					struct timespec tick={.tv_nsec=1000000};
					test_wait_loop_state("namespace orphan is adopted by PID 1","parent=%d",getppid()){
						if(getppid()==1)_exit(0);
						nanosleep(&tick,NULL);
					}
				}
				_exit(0);
			}
			if(waitpid(middle,&status,0)!=middle)_exit(6);
			if(waitpid(-1,&status,0)<0)_exit(7);
			_exit(WIFEXITED(status)?WEXITSTATUS(status):8);
		}
		if(waitpid(init,&status,0)!=init||!WIFEXITED(status))_exit(9);
		_exit(WEXITSTATUS(status));
	}
	code=outer>0&&waitpid(outer,&status,0)==outer&&WIFEXITED(status)?
		WEXITSTATUS(status):-1;
	return code==0?0:1;
}

int ktest_pid_ppid_probe(void){
	int result[2],status,code=-1;
	char value=0;
	pid_t outer,init,parent,leaf;
	if(pipe(result))return 1;
	outer=fork();
	if(outer==0){
		close(result[0]);
		if(unshare(CLONE_NEWPID))_exit(1);
		init=fork();
		if(init<0)_exit(2);
		if(init==0){
			parent=fork();
			if(parent<0)_exit(3);
			if(parent==0){
				int lifetime[2];
				if(pipe(lifetime))_exit(4);
				if(unshare(CLONE_NEWPID))_exit(4);
				leaf=fork();
				if(leaf<0)_exit(5);
				if(leaf==0){
					char closed;
					close(lifetime[1]);
					if(read(lifetime[0],&closed,1)!=0)_exit(6);
					close(lifetime[0]);
					if(!write_pipe(result[1],getppid()?'1':'0'))_exit(7);
					_exit(0);
				}
				_exit(0);
			}
			if(test_waitpid(parent,&status,0)!=parent)_exit(8);
			if(waitpid(-1,&status,0)<0)_exit(9);
			_exit(0);
		}
		_exit(0);
	}
	close(result[1]);
	if(outer<0)return 1;
	if(read(result[0],&value,1)!=1)code=2;
	else if(value!='0')code=3;
	else if(waitpid(outer,&status,0)!=outer||!WIFEXITED(status))code=4;
	else code=WEXITSTATUS(status);
	close(result[0]);
	return code==0?0:1;
}

static int read_file(const char*path,char*buf,size_t len){
	int fd=open(path,O_RDONLY);
	ssize_t used;
	if(fd<0)return -1;
	used=read(fd,buf,len-1);
	close(fd);
	if(used<0)return -1;
	buf[used]=0;
	return 0;
}

static void test_cgroup_isolation(void){
	static const char group[]="/sys/fs/cgroup/nscgtest";
	static const char procs[]="/sys/fs/cgroup/nscgtest/cgroup.procs";
	static const char mountpoint[]="/run/nscgtest-mnt";
	static const char hidden[]="/run/nscgtest-mnt/nscgtest";
	static const char visible[]="/run/nscgtest-mnt/cgroup.controllers";
	char before[128],after[128];
	char init_path[128], relative_init[160];
	int fd,status;
	pid_t pid;
	if(mkdir(group,0755))return;
	if((fd=open(procs,O_WRONLY))<0){
		rmdir(group);
		return;
	}
	if(write(fd,"0\n",2)!=2){
		close(fd);
		rmdir(group);
		return;
	}
	close(fd);
	check(read_file("/proc/self/cgroup",before,sizeof(before))==0&&
		!strcmp(before,"0::/nscgtest\n"),"cgroup: global relative path");
	pid=fork();
	if(pid==0){
		if (read_file("/proc/1/cgroup", init_path, sizeof(init_path)) ||
		    strncmp(init_path, "0::/", 4))
			_exit(39);
		/* nscgtest is one level below the global root. */
		snprintf(relative_init, sizeof(relative_init), "0::/..%s",
			 !strcmp(init_path, "0::/\n") ? "\n" : init_path + 3);
		if(unshare(CLONE_NEWCGROUP))_exit(40);
		if(read_file("/proc/self/cgroup",after,sizeof(after)))_exit(41);
		if(strcmp(after,"0::/\n"))_exit(42);
		if(read_file("/proc/1/cgroup",after,sizeof(after)))_exit(43);
		if (strcmp(after, relative_init))
			_exit(44);
		if(mkdir(mountpoint,0755)&&errno!=EEXIST)_exit(45);
		if(mount("cgroup2",mountpoint,"cgroup2",
			MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL))_exit(46);
		if(access(hidden,F_OK)==0||errno!=ENOENT)_exit(47);
		if(access(visible,F_OK))_exit(48);
		if(umount(mountpoint))_exit(49);
		rmdir(mountpoint);
		_exit(0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"cgroup: namespace roots proc and a new mount");
	check(read_file("/proc/self/cgroup",after,sizeof(after))==0&&!strcmp(before,after),
		"cgroup: sibling view is unchanged");
	if((fd=open("/sys/fs/cgroup/cgroup.procs",O_WRONLY))>=0){
		(void)write(fd,"0\n",2);
		close(fd);
	}
	check(rmdir(group)==0,"cgroup: test group removed");
}

static void test_mount_isolation(void){
	static const char shared[]="/run/nsmnt-shared";
	static const char private[]="/run/nsmnt-private";
	static const char shared_file[]="/run/nsmnt-file-source";
	static const char private_file[]="/run/nsmnt-file-target";
	static const char visible[]="/run/nsmnt-shared/marker";
	static const char hidden[]="/run/nsmnt-private/child";
	int sync[2],back[2],status,fd;
	pid_t pid;
	if(mkdir(shared,0755)||mkdir(private,0755))goto remove_files;
	if((fd=open(shared_file,O_CREAT|O_WRONLY,0600))<0)goto remove_files;
	close(fd);
	if((fd=open(private_file,O_CREAT|O_WRONLY,0600))<0)goto remove_files;
	close(fd);
	if(mount("tmpfs",shared,"tmpfs",0,NULL))goto remove_dirs;
	if((fd=open(visible,O_CREAT|O_WRONLY,0600))<0)goto unmount_shared;
	write(fd,"shared\n",7);
	close(fd);
	if(pipe(sync)||pipe(back))goto unlink_marker;
	pid=fork();
	if(pid==0){
		close(sync[0]);close(back[1]);
		if(unshare(CLONE_NEWNS))_exit(70);
		if(access(visible,F_OK))_exit(71);
		if(mount("tmpfs",private,"tmpfs",0,NULL))_exit(72);
		if((fd=open(hidden,O_CREAT|O_WRONLY,0600))<0)_exit(73);
		write(fd,"child\n",6);
		close(fd);
		if(mount(shared_file,private_file,NULL,MS_BIND,NULL))_exit(77);
		if(!write_pipe(sync[1],'r'))_exit(74);
		if(!read_pipe(back[0],'r'))_exit(75);
		if(umount(private_file))_exit(78);
		if(umount(private))_exit(76);
		_exit(0);
	}
	close(sync[1]);close(back[0]);
	check(pid>0&&read_pipe(sync[0],'r'),
		"mnt: child clones the parent mount table");
	check(access(hidden,F_OK)<0&&errno==ENOENT,
		"mnt: a child mount stays out of the parent namespace");
	check(rmdir(private)<0&&errno==EBUSY,
		"mnt: mountpoint removal checks every namespace");
	check(unlink(private_file)<0&&errno==EBUSY,
		"mnt: file mountpoint removal checks every namespace");
	if(pid>0)(void)write_pipe(back[1],'r');
	close(back[1]);close(sync[0]);
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"mnt: child unmounts only its private tree");
	unlink(visible);
unmount_shared:
	check(umount(shared)==0,"mnt: parent unmounts its shared tree");
remove_dirs:
	(void)rmdir(private);
	(void)rmdir(shared);
	return;
remove_files:
	(void)unlink(private_file);
	(void)unlink(shared_file);
	goto remove_dirs;
unlink_marker:
	unlink(visible);
	(void)umount(shared);
	goto remove_files;
}

/* MR-063 authorizes block URLs only for a caller in the initial namespaces.
 * User namespaces are disabled here, so isolate with a private mount namespace
 * instead and drop to an unused identity while keeping CAP_SYS_ADMIN: a plain
 * mount still succeeds, while a URL source is denied for its namespace. */
#define URL_TEST_ID      60000U
#define URL_CTRL_DIR     "/run/nsurl-control"
static void url_dropped_setup(void){
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3
	};
	struct __user_cap_data_struct caps[2]={{0}};
	if(unshare(CLONE_NEWNS))_exit(70);
	if(mount(NULL,"/",NULL,MS_REC|MS_PRIVATE,NULL))_exit(71);
	if(prctl(PR_SET_KEEPCAPS,1UL,0UL,0UL,0UL))_exit(72);
	if(setgroups(0,NULL))_exit(73);
	if(setgid(URL_TEST_ID))_exit(74);
	if(setuid(URL_TEST_ID))_exit(75);
	if(capget(&header,caps))_exit(76);
	caps[0].effective|=1U<<CAP_SYS_ADMIN;
	caps[0].permitted|=1U<<CAP_SYS_ADMIN;
	if(capset(&header,caps))_exit(77);
}

static bool url_setup_ok(int result){
	return result==EPERM||result==EINVAL;
}

static int isolated_mount_errno(const char*source,bool dropped){
	int status;
	pid_t pid=fork();
	if(pid==0){
		if(dropped)url_dropped_setup();
		else{
			if(unshare(CLONE_NEWNS))_exit(70);
			if(mount(NULL,"/",NULL,MS_REC|MS_PRIVATE,NULL))_exit(71);
		}
		errno=0;
		if(mount(source,"/run","zip",0,NULL)==0){
			(void)umount("/run");
			_exit(0);
		}
		_exit(errno>0&&errno<255?errno:255);
	}
	if(pid<=0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status)){
		return -1;
	}
	return WEXITSTATUS(status);
}

static int isolated_control_errno(void){
	int status;
	pid_t pid=fork();
	if(pid==0){
		url_dropped_setup();
		if(getuid()!=URL_TEST_ID||geteuid()!=URL_TEST_ID)_exit(78);
		if(mount("tmpfs",URL_CTRL_DIR,"tmpfs",0,NULL))_exit(79);
		if(umount(URL_CTRL_DIR))_exit(80);
		_exit(0);
	}
	if(pid<=0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status)){
		return -1;
	}
	return WEXITSTATUS(status);
}

static void test_url_mount_authorization(void){
	static const char block_source[]=
		"ext4://[block:partlabel:missing-review-nmf5]/archive.zip";
	static const char nested_source[]=
		"zip://[ext4://[block:partlabel:missing-review-nmf5]/a.zip]";
	static const char malformed_source[]=
		"zip://[/tmp/review-b3-nmf7-archive.zip]trailing";
	int r;
	(void)mkdir(URL_CTRL_DIR,0755);
	check(isolated_control_errno()==0,
		"mnt: a plain mount succeeds in the dropped context");
	r=isolated_mount_errno(block_source,true);
	check(url_setup_ok(r),
		"mnt: isolate a private mount namespace and drop the caller identity");
	check(r==EPERM,
		"mnt: a container root cannot mount a filesystem from a block URL");
	r=isolated_mount_errno(nested_source,true);
	check(url_setup_ok(r),"mnt: nested URL setup keeps the dropped context");
	check(r==EPERM,
		"mnt: nested bare URL sources authorize their inner block URL");
	r=isolated_mount_errno(malformed_source,true);
	check(url_setup_ok(r),"mnt: malformed URL setup keeps the dropped context");
	check(r==EINVAL,"mnt: reject non-slash text after a bare URL source");
	r=isolated_mount_errno(malformed_source,false);
	check(r==EINVAL,
		"mnt: a privileged caller rejects trailing URL source text");
	(void)rmdir(URL_CTRL_DIR);
}

static bool url_cache_archive(const char*path,char marker,mode_t mode){
	unsigned char image[]={
		0x50,0x4b,0x03,0x04,0x14,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x21,0x5c,0x8c,0xb3,
		0x61,0x34,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x78,0x4f,
		0x50,0x4b,0x01,0x02,0x14,0x03,0x14,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x21,0x5c,
		0x8c,0xb3,0x61,0x34,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x00,
		0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xa4,0x81,0x00,0x00,0x00,0x00,0x78,0x50,
		0x4b,0x05,0x06,0x00,0x00,0x00,0x00,0x01,0x00,0x01,0x00,0x2f,0x00,0x00,0x00,0x20,
		0x00,0x00,0x00,0x00,0x00,
	};
	uint32_t crc=UINT32_MAX^(unsigned char)marker;
	for(unsigned bit=0;bit<8;bit++)crc=(crc>>1)^((crc&1U)?0xedb88320U:0);
	crc^=UINT32_MAX;
	image[31]=(unsigned char)marker;
	for(unsigned byte=0;byte<4;byte++){
		image[14+byte]=(unsigned char)(crc>>(8U*byte));
		image[48+byte]=(unsigned char)(crc>>(8U*byte));
	}
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,mode);
	if(fd<0)return false;
	bool written=write(fd,image,sizeof(image))==(ssize_t)sizeof(image);
	return close(fd)==0&&written;
}

static bool url_cache_marker(const char*path,char expected){
	char marker=0;
	int fd=open(path,O_RDONLY);
	if(fd<0)return false;
	bool matches=read(fd,&marker,1)==1&&marker==expected;
	return close(fd)==0&&matches;
}

static bool url_cache_child_passed(pid_t child){
	int status=0;
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0;
}

static void test_url_cache_authorization(void){
	static const char directory[]="/tmp/nsurl-cache";
	static const char private_path[]="/tmp/nsurl-cache/private.zip";
	static const char public_path[]="/tmp/nsurl-cache/archive.zip";
	static const char private_url[]="zip://[/tmp/nsurl-cache/private.zip]/x";
	static const char public_url[]="zip://[/tmp/nsurl-cache/archive.zip]/x";
	static const char public_root[]="zip://[/tmp/nsurl-cache/archive.zip]/";
	static const char jail[]="/tmp/nsurl-cache-root";
	pid_t child;
	char overlong[512];
	int fd=open("unknown-gatef://[/tmp/missing]/",O_RDONLY);
	check(fd<0&&errno==ENODEV,"url-cache: unknown schemes fail closed");
	if(fd>=0)close(fd);
	memset(overlong,'a',sizeof(overlong));
	memcpy(overlong+sizeof(overlong)-sizeof("://[/tmp/missing]/"),
		"://[/tmp/missing]/",sizeof("://[/tmp/missing]/"));
	fd=open(overlong,O_RDONLY);
	check(fd<0&&errno==ENAMETOOLONG,"url-cache: overlong schemes fail closed");
	if(fd>=0)close(fd);
	(void)mkdir(directory,0755);
	check(url_cache_archive(private_path,'O',0600),"url-cache: create a private archive");
	check(url_cache_marker(private_url,'O'),"url-cache: root primes the private archive");
	child=fork();
	if(child==0){
		if(setgroups(0,NULL))_exit(70);
		if(setgid(URL_TEST_ID))_exit(71);
		if(setuid(URL_TEST_ID))_exit(72);
		int fd=open(private_path,O_RDONLY);
		if(fd>=0||errno!=EACCES)_exit(73);
		fd=open(private_url,O_RDONLY);
		_exit(fd<0&&errno==EACCES?0:1);
	}
	check(url_cache_child_passed(child),"url-cache: a root-primed archive still requires source DAC");
	check(url_cache_archive(public_path,'O',0644),"url-cache: create the outside namespace archive");
	check(url_cache_marker(public_url,'O'),"url-cache: prime the outside mount namespace");
	child=fork();
	if(child==0){
		if(unshare(CLONE_NEWNS))_exit(74);
		if(mount(NULL,"/",NULL,MS_REC|MS_PRIVATE,NULL))_exit(75);
		if(mount("tmpfs",directory,"tmpfs",0,NULL))_exit(76);
		if(!url_cache_archive(public_path,'I',0644))_exit(77);
		bool matches=url_cache_marker(public_url,'I');
		if(umount(public_root))_exit(78);
		_exit(matches?0:1);
	}
	check(url_cache_child_passed(child),"url-cache: a private mount namespace resolves its own archive");
	(void)mkdir(jail,0755);
	(void)mkdir("/tmp/nsurl-cache-root/tmp",0755);
	(void)mkdir("/tmp/nsurl-cache-root/tmp/nsurl-cache",0755);
	check(url_cache_archive("/tmp/nsurl-cache-root/tmp/nsurl-cache/archive.zip",'I',0644),
		"url-cache: create the archive inside the chroot");
	check(url_cache_marker(public_url,'O'),"url-cache: prime the archive outside the chroot");
	child=fork();
	if(child==0){
		if(chroot(jail))_exit(79);
		if(chdir("/"))_exit(80);
		bool matches=url_cache_marker(public_url,'I');
		if(umount(public_root))_exit(81);
		_exit(matches?0:1);
	}
	check(url_cache_child_passed(child),"url-cache: a chroot resolves its own archive");
	(void)umount("zip://[/tmp/nsurl-cache/private.zip]/");
	(void)umount(public_root);
	(void)unlink(private_path);
	(void)unlink(public_path);
	(void)unlink("/tmp/nsurl-cache-root/tmp/nsurl-cache/archive.zip");
	(void)rmdir("/tmp/nsurl-cache-root/tmp/nsurl-cache");
	(void)rmdir("/tmp/nsurl-cache-root/tmp");
	(void)rmdir(jail);
	(void)rmdir(directory);
}

static void test_time_isolation(void){
	static const char offsets[]=
		"monotonic 100 0\nboottime 200 0\n";
	static const char expected[]=
		"monotonic         100         0\n"
		"boottime          200         0\n";
	static const char invalid[]="monotonic 1 1000000000\n";
	static const char numeric[]="1 100 0\n";
	struct timespec before,after,child_time,realtime_child,coarse;
	char caller_namespace[80],current_namespace[80],stat_text[256];
	ssize_t caller_length,current_length;
	long long parent_start_stat=-1;
	int fd,status;
	pid_t pid;
	{
		int initial=open("/proc/self/timens_offsets",O_WRONLY);
		errno=0;
		check(initial>=0&&write(initial,"1 0 0\n",6)<0&&errno==EACCES,
			"time: initial namespace offsets are frozen");
		if(initial>=0)close(initial);
	}
	pid=fork();
	if(pid==0){
		if(unshare(CLONE_NEWTIME|CLONE_NEWUTS))_exit(60);
		_exit(0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"time: combine namespace creation in one transaction");
	check(clock_gettime(CLOCK_MONOTONIC,&before)==0,"time: initial monotonic clock");
	check(read_file("/proc/self/stat",stat_text,sizeof(stat_text))==0&&
		(parent_start_stat=proc_stat_field(stat_text,22))>=0,
		"time: read the parent stat start time");
	caller_length=readlink("/proc/self/ns/time",caller_namespace,sizeof(caller_namespace));
	check(unshare(CLONE_NEWTIME)==0,"time: prepare namespace for children");
	current_length=readlink("/proc/self/ns/time",current_namespace,sizeof(current_namespace));
	check(clock_gettime(CLOCK_MONOTONIC,&after)==0&&
		(after.tv_sec>before.tv_sec||(after.tv_sec==before.tv_sec&&after.tv_nsec>=before.tv_nsec))&&
		caller_length>0&&current_length==caller_length&&
		!memcmp(caller_namespace,current_namespace,(size_t)caller_length),
		"time: unshare leaves the caller clock alone");
	if((fd=open("/proc/self/timens_offsets",O_WRONLY))<0){
		check(false,"time: open future offsets");
		return;
	}
	check(write(fd,invalid,sizeof(invalid)-1)<0&&errno==EINVAL,
		"time: reject unnormalized offsets");
	check(write(fd,numeric,sizeof(numeric)-1)==(ssize_t)(sizeof(numeric)-1),
		"time: accept numeric clock names");
	errno=0;
	check(pwrite(fd,numeric,sizeof(numeric)-1,1)<0&&errno==EINVAL,
		"time: timens offsets reject nonzero pwrite offsets");
	check(write(fd,offsets,sizeof(offsets)-1)==(ssize_t)(sizeof(offsets)-1),
		"time: configure future offsets before fork");
	close(fd);
	{
		pid_t reader=fork();
		if(reader==0){
			char target_path[64],target_text[256];
			snprintf(target_path,sizeof(target_path),"/proc/%d/stat",(int)getppid());
			if(read_file(target_path,target_text,sizeof(target_text))!=0||
				proc_stat_field(target_text,22)<parent_start_stat+20000)_exit(68);
			_exit(0);
		}
		int reader_status=0;
		check(reader>0&&waitpid(reader,&reader_status,0)==reader&&
			WIFEXITED(reader_status)&&WEXITSTATUS(reader_status)==0,
			"time: stat starttime uses the reader namespace");
	}
	{
		int ready[2],go[2];
		pid_t gone=-1;
		bool stale_errno=false;
		if(pipe(ready)==0&&pipe(go)==0&&(gone=fork())==0){
			char byte;
			close(ready[0]);close(go[1]);
			if(unshare(CLONE_NEWTIME)!=0||write(ready[1],"r",1)!=1||
				read(go[0],&byte,1)!=1)_exit(70);
			_exit(0);
		}
		if(gone>0){
			char byte,path[64];
			close(ready[1]);close(go[0]);
			if(read(ready[0],&byte,1)==1){
				snprintf(path,sizeof(path),"/proc/%d/timens_offsets",(int)gone);
				int stale=open(path,O_RDWR);
				if(stale>=0){
					(void)write(go[1],"g",1);
					(void)waitpid(gone,NULL,0);
					errno=0;
					stale_errno=write(stale,numeric,sizeof(numeric)-1)<0&&errno==ESRCH;
					close(stale);
				}
			}
			close(ready[0]);close(go[1]);
		}
		check(stale_errno,"time: stale timens offsets returns ESRCH");
	}
	pid=fork();
	if(pid==0){
		struct __user_cap_header_struct header={
			.version=_LINUX_CAPABILITY_VERSION_3
		};
		struct __user_cap_data_struct caps[2]={{0}};
		struct __user_cap_data_struct sys_time[2]={{1U<<CAP_SYS_TIME,1U<<CAP_SYS_TIME,0},{0}};
		if(unshare(CLONE_NEWTIME)!=0)_exit(64);
		if(capset(&header,sys_time)!=0)_exit(65);
		int opened=open("/proc/self/timens_offsets",O_WRONLY);
		if(opened<0||capset(&header,caps)!=0)_exit(66);
		errno=0;
		if(write(opened,numeric,sizeof(numeric)-1)>=0||errno!=EPERM)_exit(67);
		close(opened);
		_exit(0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"time: timens offsets rejects a writer that dropped its capability");
	{
		pthread_t thread;
		time_thread_limit=before.tv_sec+99;
		if(pthread_create(&thread,NULL,time_thread_main,NULL)==0){
			(void)pthread_join(thread,NULL);
			check(time_thread_ok,"time: thread keeps the caller clock");
		}else check(false,"time: thread keeps the caller clock");
	}
	check(clock_gettime(CLOCK_REALTIME,&realtime_child)==0,
		"time: initial realtime clock");
	pid=fork();
	if(pid==0){
		char text[256];
		struct itimerspec timer={{0},{0}},expired;
		uint64_t fired=0;
		int timerfd;
		if(read_file("/proc/self/stat",text,sizeof(text))!=0||
			proc_stat_field(text,22)<parent_start_stat+15000)_exit(57);
		if(clock_gettime(CLOCK_MONOTONIC,&child_time))_exit(50);
		if(child_time.tv_sec<before.tv_sec+99)_exit(51);
		if(read_file("/proc/self/timens_offsets",text,sizeof(text)))_exit(52);
		if(strcmp(text,expected))_exit(53);
		if(clock_gettime(CLOCK_MONOTONIC_COARSE,&coarse)||
			coarse.tv_sec<before.tv_sec+99)_exit(55);
		if(clock_gettime(CLOCK_REALTIME,&child_time)||
			child_time.tv_sec>=realtime_child.tv_sec+99)_exit(56);
		timer.it_value.tv_sec=100;
		if((timerfd=timerfd_create(CLOCK_MONOTONIC,TFD_NONBLOCK))<0)_exit(57);
		if(timerfd_settime(timerfd,TFD_TIMER_ABSTIME,&timer,&expired))_exit(58);
		if(read(timerfd,&fired,sizeof(fired))!=sizeof(fired)||!fired)_exit(59);
		close(timerfd);
		if((fd=open("/proc/self/timens_offsets",O_WRONLY))>=0){
			if(write(fd,numeric,sizeof(numeric)-1)>=0)_exit(54);
			close(fd);
		}
		_exit(0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"time: child clock uses configured offsets and freezes");
	pid=fork();
	if(pid==0){
		struct timespec boot;
		long long uptime_cs,boot_cs;
		if(clock_gettime(CLOCK_BOOTTIME,&boot))_exit(61);
		if(uptime_centiseconds("/proc/uptime",&uptime_cs))_exit(62);
		if(boot.tv_sec<0||boot.tv_sec>92233720368547758LL)_exit(63);
		boot_cs=(long long)boot.tv_sec*100+boot.tv_nsec/10000000;
		if(uptime_cs<boot_cs-100||uptime_cs>boot_cs+100)_exit(64);
		_exit(0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"time: child namespace uptime follows CLOCK_BOOTTIME");
	pid=fork();
	if(pid==0){
		char text[256];
		long long uptime_cs,stat_start;
		if(uptime_centiseconds("/proc/uptime",&uptime_cs))_exit(65);
		if(read_file("/proc/self/stat",text,sizeof(text))!=0||
			(stat_start=proc_stat_field(text,22))<0)_exit(66);
		if(stat_start>uptime_cs+2||uptime_cs-stat_start>500)_exit(67);
		_exit(0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,
		"time: child namespace uptime agrees with stat starttime");
	pid=fork();
	if(pid==0){
		static const char exec_offsets[]="monotonic 200 0\nboottime 300 0\n";
		char minimum[32];
		char*const probe_argv[]={"ktest","--time-ns-probe",NULL};
		char*probe_env[]={minimum,NULL};
		struct timespec base;
		if(clock_gettime(CLOCK_MONOTONIC,&base))_exit(65);
		snprintf(minimum,sizeof(minimum),"KTEST_TIME_NS_MIN=%lld",(long long)base.tv_sec);
		if(unshare(CLONE_NEWTIME))_exit(61);
		if((fd=open("/proc/self/timens_offsets",O_WRONLY))<0)_exit(62);
		if(write(fd,exec_offsets,sizeof(exec_offsets)-1)!=(ssize_t)(sizeof(exec_offsets)-1))_exit(63);
		close(fd);
		execve("/usr/bin/ktest",probe_argv,probe_env);
		_exit(64);
	}
	pid=pid>0?waitpid(pid,&status,0):-1;
	check(pid>0&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"time: exec promotes the future clock namespace");
	if(pid>0&&WIFEXITED(status)&&WEXITSTATUS(status)!=0)
		printf("ktest: time exec probe status %d\n",WEXITSTATUS(status));
}

static void test_mount_bind(void){
	static const char source[]="/run/nsbind-src";
	static const char target[]="/run/nsbind-dst";
	static const char marker[]="/run/nsbind-src/marker";
	static const char alias[]="/run/nsbind-dst/marker";
	char data[8]={0};
	struct stat src_stat,dst_stat;
	int fd;
	if(mkdir(source,0755)||mkdir(target,0755))goto cleanup_dirs;
	if(mount("tmpfs",source,"tmpfs",0,NULL))goto cleanup_dirs;
	if((fd=open(marker,O_CREAT|O_WRONLY,0600))<0)goto unmount_source;
	write(fd,"bind\n",5);
	close(fd);
	if(mount(source,target,NULL,MS_BIND,NULL))check(false,"mnt: bind mount");
	if(access(alias,F_OK))check(false,"mnt: bind target is populated");
	check(stat(source,&src_stat)==0&&stat(target,&dst_stat)==0&&
		src_stat.st_ino==dst_stat.st_ino,"mnt: bind shares the source inode");
	if((fd=open(alias,O_RDONLY))<0)check(false,"mnt: bind exposes source contents");
	else{
		check(read(fd,data,sizeof(data))==5&&!strcmp(data,"bind\n"),
			"mnt: bind exposes source contents");
		close(fd);
	}
	check(umount(target)==0,"mnt: unmount bind alias");
	check(access(alias,F_OK)<0&&errno==ENOENT,
		"mnt: bind alias disappears without the source");
	check(access(marker,F_OK)==0,"mnt: unmounting a bind keeps the source");
unlink_marker:
	unlink(marker);
unmount_source:
	check(umount(source)==0,"mnt: unmount bind source");
cleanup_dirs:
	(void)rmdir(target);
	(void)rmdir(source);
}

static void test_mount_file_alias(void){
	static const char source[]="/run/nsfile-src";
	static const char target[]="/run/nsfile-dst";
	static const char move_source[]="/run/nsfile-move-src";
	static const char move_target[]="/run/nsfile-move-dst";
	static const char moved[]="/run/nsfile-moved";
	int fd;
	unlink(source);unlink(target);unlink(move_source);unlink(move_target);unlink(moved);
	if((fd=open(source,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	if((fd=open(target,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	if(mount(source,target,NULL,MS_BIND,NULL)==0){
		check(umount2(target,0)==0,
			"mnt: unmount a non-directory bind through umount2");
	}else check(false,"mnt: create a non-directory bind for umount2");
	if(mount(source,target,NULL,MS_BIND,NULL)==0){
		errno=0;
		check(umount2("/run/nsfile-dst/",0)<0&&errno==ENOTDIR,
			"mnt: a trailing slash still requires a directory");
		(void)umount2(target,0);
	}
	if((fd=open(move_source,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	if((fd=open(move_target,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	if((fd=open(moved,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	if(mount(move_source,move_target,NULL,MS_BIND,NULL)==0){
		errno=0;
		check(mount(move_target,"/run/nsfile-moved/",NULL,MS_MOVE,NULL)<0&&
			errno==ENOTDIR,
			"mnt: a move target trailing slash requires a directory");
		check(mount(move_target,moved,NULL,MS_MOVE,NULL)==0,
			"mnt: move a non-directory bind to another file");
		(void)umount2(moved,MNT_DETACH);
	}else check(false,"mnt: create a non-directory bind for moving");
	unlink(moved);unlink(move_target);unlink(move_source);
	unlink(target);unlink(source);
}

static void test_mount_tree(void){
	static const char src[]="/run/nsrec-src";
	static const char sub[]="/run/nsrec-src/sub";
	static const char dst[]="/run/nsrec-dst";
	static const char alias_sub[]="/run/nsrec-dst/sub";
	static const char file[]="/run/nsrec-src/sub/file";
	static const char alias[]="/run/nsrec-dst/sub/file";
	int fd;
	if(mkdir(src,0755)||mkdir(dst,0755))goto cleanup_dirs;
	if(mount("tmpfs",src,"tmpfs",0,NULL))goto cleanup_dirs;
	if(mkdir(sub,0755))goto unmount_src;
	if(mount("tmpfs",sub,"tmpfs",0,NULL))goto remove_sub;
	if((fd=open(file,O_CREAT|O_WRONLY,0600))>=0){write(fd,"tree\n",5);close(fd);}
	check(mount(src,dst,NULL,MS_BIND|MS_REC,NULL)==0,
		"mnt: recursive bind");
	check(access(alias,F_OK)==0,"mnt: recursive bind copies child mounts");
	check(umount(alias_sub)==0&&umount(dst)==0,
		"mnt: recursive bind teardown");
	check(umount(sub)==0,"mnt: child mount teardown");
remove_sub:
	rmdir(sub);
unmount_src:
	check(umount(src)==0,"mnt: recursive source teardown");
cleanup_dirs:
	(void)rmdir(dst);
	(void)rmdir(src);
}

static void test_mount_move(void){
	static const char src[]="/run/nsmv-src";
	static const char dst[]="/run/nsmv-dst";
	static const char sub[]="/run/nsmv-src/sub";
	static const char file[]="/run/nsmv-src/file";
	static const char moved[]="/run/nsmv-dst/file";
	static const char child_old[]="/run/nsmv-src/sub/marker";
	static const char child_new[]="/run/nsmv-dst/sub/marker";
	int fd;
	if(mkdir(src,0755)||mkdir(dst,0755))goto cleanup_dirs;
	if(mkdir(sub,0755))goto cleanup_dirs;
	if(mount("tmpfs",src,"tmpfs",0,NULL))goto cleanup_dirs;
	if(mkdir(sub,0755)&&errno!=EEXIST)goto unmount_src;
	if(mount("tmpfs",sub,"tmpfs",0,NULL))goto unmount_src;
	if((fd=open(child_old,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	if((fd=open(file,O_CREAT|O_WRONLY,0600))>=0){write(fd,"move\n",5);close(fd);}
	check(mount(src,dst,NULL,MS_MOVE,NULL)==0,"mnt: move a mount tree");
	check(access(file,F_OK)<0&&access(moved,F_OK)==0,
		"mnt: moved mount leaves the old path");
	check(access(child_new,F_OK)==0,
		"mnt: a descendant mount follows its moved parent");
	check(access(child_old,F_OK)<0&&errno==ENOENT,
		"mnt: a moved descendant leaves the old path");
	(void)umount2("/run/nsmv-dst/sub",MNT_DETACH);
	(void)umount2("/run/nsmv-src/sub",MNT_DETACH);
	check(umount(dst)==0,"mnt: moved mount teardown");
unmount_src:
	(void)umount(src);
cleanup_dirs:
	(void)rmdir(sub);
	(void)rmdir(dst);
	(void)rmdir(src);
	{
		static const char bind_src[]="/run/nsmv-bind-src";
		static const char bind_dst[]="/run/nsmv-bind-dst";
		static const char bind_sub[]="/run/nsmv-bind-src/sub";
		(void)rmdir(bind_sub);
		(void)rmdir(bind_dst);
		(void)rmdir(bind_src);
		if(mkdir(bind_src,0755)||mkdir(bind_dst,0755))return;
		if(mount("tmpfs",bind_src,"tmpfs",0,NULL))return;
		if(mkdir(bind_sub,0755)||mount(bind_src,bind_sub,NULL,MS_BIND,NULL)){
			(void)umount(bind_src);
			return;
		}
		errno=0;
		check(mount(bind_src,bind_dst,NULL,MS_MOVE,NULL)<0&&errno==EBUSY,
			"mnt: a bind child keeps a move atomic");
		check(access(bind_sub,F_OK)==0,
			"mnt: a rejected move leaves the subtree in place");
		(void)umount(bind_sub);
		(void)umount(bind_src);
		(void)rmdir(bind_sub);
		(void)rmdir(bind_dst);
		(void)rmdir(bind_src);
	}
	{
		static const char conf_src[]="/run/nsmv-conf-src";
		static const char conf_dst[]="/run/nsmv-conf-dst";
		static const char conf_src_sub[]="/run/nsmv-conf-src/sub";
		static const char conf_dst_sub[]="/run/nsmv-conf-dst/sub";
		static const char conf_marker[]="/run/nsmv-conf-src/marker";
		(void)rmdir(conf_dst_sub);
		(void)rmdir(conf_src_sub);
		(void)rmdir(conf_dst);
		(void)rmdir(conf_src);
		if(mkdir(conf_src,0755)||mkdir(conf_dst,0755)||
			mkdir(conf_dst_sub,0755))return;
		if(mount("tmpfs",conf_src,"tmpfs",0,NULL))goto cleanup_conf;
		if(mkdir(conf_src_sub,0755)||
			mount("tmpfs",conf_src_sub,"tmpfs",0,NULL)||
			mount("tmpfs",conf_dst_sub,"tmpfs",0,NULL)){
			(void)umount(conf_src);
			goto cleanup_conf;
		}
		if((fd=open(conf_marker,O_CREAT|O_WRONLY,0600))>=0)close(fd);
		errno=0;
		check(mount(conf_src,conf_dst,NULL,MS_MOVE,NULL)<0&&errno==EBUSY,
			"mnt: a destination descendant conflict aborts the move");
		check(access(conf_marker,F_OK)==0,
			"mnt: a rejected move leaves the source tree in place");
		check(access("/run/nsmv-conf-dst/marker",F_OK)<0&&errno==ENOENT,
			"mnt: a rejected move does not publish the target tree");
		(void)umount(conf_dst_sub);
		(void)umount(conf_src_sub);
		(void)umount(conf_src);
cleanup_conf:
		(void)rmdir(conf_dst_sub);
		(void)rmdir(conf_src_sub);
		(void)rmdir(conf_dst);
		(void)rmdir(conf_src);
	}
}

static void test_mount_prune(void){
	static const char src[]="/run/nsprune-src";
	static const char dst[]="/run/nsprune-dst";
	static const char hidden[]="/run/nsprune-src/hidden";
	static const char marker[]="/run/nsprune-src/hidden/marker";
	int fd;
	if(mkdir(src,0755)||mkdir(dst,0755)||mkdir(hidden,0755))goto cleanup_dirs;
	if(mount("tmpfs",src,"tmpfs",0,NULL))goto cleanup_dirs;
	if(mkdir(hidden,0755)||mount("tmpfs",hidden,"tmpfs",0,NULL))goto unmount_src;
	if((fd=open(marker,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	check(mount(NULL,hidden,NULL,MS_UNBINDABLE,NULL)==0,
		"mnt: mark a descendant unbindable");
	check(mount(src,dst,NULL,MS_BIND|MS_REC,NULL)==0,
		"mnt: recursive bind skips an unbindable descendant");
	check(access("/run/nsprune-dst/hidden/marker",F_OK)<0&&errno==ENOENT,
		"mnt: unbindable subtree is not copied");
	check(umount(dst)==0,"mnt: pruned bind teardown");
	check(umount(hidden)==0,"mnt: hidden mount teardown");
unmount_src:
	check(umount(src)==0,"mnt: prune source teardown");
cleanup_dirs:
	(void)rmdir(hidden);
	(void)rmdir(dst);
	(void)rmdir(src);
}

static void test_mount_pivot(void){
	static const char root[]="/run/nspivot-new";
	static const char put[]="/run/nspivot-new/old";
	static const char marker[]="/run/nspivot-new/marker";
	static const char oldmark[]="/nspivot-oldmark";
	int fd,status;
	pid_t pid;
	if(mkdir(root,0755))return;
	if(mount("tmpfs",root,"tmpfs",0,NULL))goto cleanup_root;
	if(mkdir(put,0755))goto unmount_root;
	if((fd=open(marker,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	if((fd=open(oldmark,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	pid=fork();
	if(pid==0){
		char cwd[8];
		if(pivot_root(root,put))_exit(80);
		if(chdir("/"))_exit(81);
		if(access("/marker",F_OK))_exit(82);
		if(access("/old/nspivot-oldmark",F_OK))_exit(83);
		if(access("/../nspivot-oldmark",F_OK)==0||errno!=ENOENT)_exit(84);
		if(!getcwd(cwd,sizeof(cwd))||strcmp(cwd,"/"))_exit(85);
		_exit(0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"mnt: pivot_root switches the task root");
	check(access(marker,F_OK)==0,"mnt: pivot_root leaves the parent unchanged");
	check(umount(put)==0,"mnt: detach the old root from put_old");
	unlink(oldmark);
unmount_root:
	check(umount(root)==0,"mnt: pivot root teardown");
cleanup_root:
	(void)rmdir(put);
	(void)rmdir(root);
}

static void test_mount_propagation(void){
	static const char root[]="/run/nsprop-root";
	static const char child[]="/run/nsprop-root/child";
	static const char bind[]="/run/nsprop-bind";
	if(mkdir(root,0755)||mkdir(child,0755)||mkdir(bind,0755))goto cleanup_dirs;
	if(mount("tmpfs",root,"tmpfs",0,NULL))goto cleanup_dirs;
	if(mount("tmpfs",child,"tmpfs",0,NULL))goto unmount_root;
	check(mount(NULL,root,NULL,MS_SHARED,NULL)<0&&errno==EOPNOTSUPP,
		"mnt: reject shared propagation");
	check(mount(NULL,root,NULL,MS_SLAVE,NULL)<0&&errno==EOPNOTSUPP,
		"mnt: reject slave propagation");
	check(mount(NULL,root,NULL,MS_REC|MS_UNBINDABLE,NULL)==0,
		"mnt: recursive unbindable propagation");
	check(mount(root,bind,NULL,MS_BIND,NULL)<0&&errno==EINVAL,
		"mnt: unbindable recursion covers the tree");
	check(mount(NULL,root,NULL,MS_REC|MS_SHARED,NULL)<0&&
		errno==EOPNOTSUPP,"mnt: reject recursive shared propagation");
	check(mount(NULL,root,NULL,MS_REC|MS_SLAVE,NULL)<0&&
		errno==EOPNOTSUPP,"mnt: reject recursive slave propagation");
	check(mount(root,bind,NULL,MS_BIND,NULL)<0&&errno==EINVAL,
		"mnt: rejected propagation leaves the tree unchanged");
	check(mount(NULL,root,NULL,MS_REC|MS_PRIVATE,NULL)==0,
		"mnt: recursive private propagation");
	check(mount(root,bind,NULL,MS_BIND,NULL)==0,
		"mnt: private propagation restores bindability");
	check(umount(bind)==0,"mnt: propagation bind teardown");
	check(umount(child)==0,"mnt: propagation child teardown");
unmount_root:
	check(umount(root)==0,"mnt: propagation source teardown");
cleanup_dirs:
	(void)rmdir(bind);
	(void)rmdir(child);
	(void)rmdir(root);
}

static void test_mount_flags(void){
	static const char src[]="/run/nsflag-src";
	static const char dst[]="/run/nsflag-dst";
	static const char file[]="/run/nsflag-src/file";
	static const char exp[]="/run/nsflag-exp";
	static const char parent[]="/run/nsflag-parent";
	static const char child[]="/run/nsflag-parent/child";
	int fd;
	if(mkdir(src,0755)||mkdir(dst,0755)||mkdir(exp,0755)||
		mkdir(parent,0755)||mkdir(child,0755))goto cleanup_dirs;
	if(mount("tmpfs",src,"tmpfs",0,NULL))goto cleanup_dirs;
	if((fd=open(file,O_CREAT|O_WRONLY,0600))>=0)close(fd);
	check(mount(NULL,src,NULL,MS_REMOUNT|MS_RDONLY,NULL)==0,
		"mnt: remount read-only");
	check(open(file,O_WRONLY)<0&&errno==EROFS,"mnt: remount locks writes");
	check(mount(NULL,src,NULL,MS_REMOUNT,NULL)==0,
		"mnt: remount read-write");
	if((fd=open(file,O_WRONLY))>=0)close(fd);
	check(fd>=0,"mnt: remount restores writes");
	check(mount(NULL,src,NULL,MS_UNBINDABLE,NULL)==0,
		"mnt: mark a mount unbindable");
	check(mount(src,dst,NULL,MS_BIND,NULL)<0&&errno==EINVAL,
		"mnt: reject binding an unbindable mount");
	check(mount(NULL,src,NULL,MS_REC|MS_PRIVATE,NULL)==0,
		"mnt: recursive private propagation");
	if(mount("tmpfs",exp,"tmpfs",0,NULL)==0){
		check(umount2(exp,MNT_EXPIRE)<0&&errno==EAGAIN,
			"mnt: first expire probe reports busy");
		check(umount2(exp,MNT_EXPIRE)==0,"mnt: second expire unmounts");
	}
	check(mount("tmpfs",exp,"tmpfs",0,NULL)==0,"mnt: detach mount");
	check(umount2(exp,MNT_DETACH)==0,"mnt: lazy unmount");
	if(mount("tmpfs",child,"tmpfs",0,NULL)==0){
		check(umount2(parent,MNT_DETACH)<0&&errno==EINVAL,
			"mnt: lazy unmount requires an exact mount point");
		check(access(child,F_OK)==0,
			"mnt: rejected lazy unmount keeps a child mount");
		check(umount(child)==0,"mnt: child mount teardown");
	}
	check(umount(src)==0,"mnt: flag source teardown");
cleanup_dirs:
	(void)rmdir(exp);
	(void)rmdir(child);
	(void)rmdir(parent);
	(void)rmdir(dst);
	(void)rmdir(src);
}

static char fs_clone_stack[16384];

static int fs_clone_child(void*arg){
	const char*path=arg;
	chdir(path);
	return 0;
}

static void test_fs_context(void){
	static const char root[]="/run/nsfs-root";
	static const char outside[]="/run/nsfs-outside";
	static const char marker[]="/run/nsfs-root/marker";
	char path[256],saved[256];
	int fd,status;
	pid_t pid;
	if(!getcwd(saved,sizeof(saved)))return;
	if(mkdir(root,0755)&&errno!=EEXIST)return;
	if((fd=open(marker,O_CREAT|O_WRONLY|O_TRUNC,0600))<0)goto remove_root;
	close(fd);
	if((fd=open(outside,O_CREAT|O_WRONLY|O_TRUNC,0600))<0)goto unlink_marker;
	close(fd);
	if(chdir("/run"))goto cleanup_files;
	pid=__clone(fs_clone_child,fs_clone_stack+sizeof(fs_clone_stack),
		CLONE_FS|SIGCHLD,(void*)"/",NULL,NULL,NULL);
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"fs: CLONE_FS child clone");
	check(getcwd(path,sizeof(path))&&!strcmp(path,"/"),
		"fs: CLONE_FS shares a working directory change");
	check(chdir(saved)==0,"fs: reset shared working directory");
	check(chdir("/run")==0,"fs: enter the test directory");
	pid=fork();
	if(pid==0)_exit(chdir("/")?1:0);
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"fs: fork working directory change");
	check(getcwd(path,sizeof(path))&&!strcmp(path,"/run"),
		"fs: fork copies the working directory");
	pid=fork();
	if(pid==0){
		if(unshare(CLONE_FS))_exit(1);
		_exit(chdir("/")?2:0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"fs: unshare(CLONE_FS)");
	check(getcwd(path,sizeof(path))&&!strcmp(path,"/run"),
		"fs: unshare separates the working directory");
	pid=fork();
	if(pid==0){
		char cwd_text[16];
		if(chroot(root))_exit(1);
		if(chdir("/"))_exit(2);
		if(access("/marker",F_OK))_exit(3);
		if(access("/../nsfs-outside",F_OK)==0||errno!=ENOENT)_exit(4);
		if(!getcwd(cwd_text,sizeof(cwd_text))||strcmp(cwd_text,"/"))_exit(5);
		_exit(0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"fs: chroot clamps lookup at its root");
cleanup_files:
	unlink(outside);
unlink_marker:
	unlink(marker);
remove_root:
	rmdir(root);
}

/* A mount that came from another one stays itself after a move, and the root stays mounted. */
static void test_mount_moved_bind(void){
	static const char*const dirs[]={"/run/nsmoved","/run/nsmoved/a","/run/nsmoved/b","/run/nsmoved/c","/run/nsmoved/d"};
	struct stat before,after;
	int status=-1;
	pid_t pid;
	mkdir(dirs[0],0755);
	pid=fork();
	if(!pid){
		if(unshare(CLONE_NEWNS)||mount("tmpfs",dirs[0],"tmpfs",0,NULL))_exit(70);
		for(unsigned i=1;i<5;i++)if(mkdir(dirs[i],0755))_exit(71);
		if(mount("tmpfs",dirs[1],"tmpfs",0,NULL)||mount(dirs[1],dirs[2],NULL,MS_BIND,NULL))_exit(72);
		if(mount(dirs[2],dirs[3],NULL,MS_MOVE,NULL))_exit(73);
		if(mount(NULL,dirs[3],NULL,MS_REMOUNT|MS_BIND|MS_RDONLY,NULL))_exit(74);
		if(mount(NULL,dirs[3],NULL,MS_PRIVATE,NULL))_exit(75);
		if(mount(dirs[3],dirs[4],NULL,MS_MOVE,NULL))_exit(76);
		if(umount2(dirs[4],MNT_DETACH))_exit(77);
		if(stat("/",&before)||!umount2("/",MNT_DETACH)||errno!=EINVAL)_exit(78);
		if(stat("/",&after)||before.st_dev!=after.st_dev||access(dirs[1],F_OK))_exit(79);
		_exit(0);
	}
	bool done=pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status);
	if(!done||WEXITSTATUS(status))printf("  moved bind: step %d\n",done?WEXITSTATUS(status):-1);
	check(done&&!WEXITSTATUS(status),"mnt: a moved bind mount can be changed and moved again");
	rmdir(dirs[0]);
}

/* Leaving the old root behind, as a container does: only the root of the namespace itself has to stay. */
static void test_mount_pivot_detach(void){
	static const char root[]="/run/nsleave",put[]="/run/nsleave/old";
	int status=-1;
	pid_t pid;
	mkdir(root,0755);
	pid=fork();
	if(!pid){
		if(unshare(CLONE_NEWNS)||mount("tmpfs",root,"tmpfs",0,NULL)||mkdir(put,0755)||chdir(root))_exit(70);
		// one root cannot be stacked on the other here, which Linux allows
		if(!pivot_root(".",".")||errno!=EBUSY)_exit(71);
		if(pivot_root(root,put)||chdir("/")||access("/old/run",F_OK))_exit(72);
		if(umount2("/old",MNT_DETACH)||!access("/old/run",F_OK)||errno!=ENOENT)_exit(73);
		if(rmdir("/old")||mkdir("/new",0755))_exit(74);
		if(umount2("/",MNT_DETACH))_exit(75);
		_exit(0);
	}
	bool done=pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status);
	if(!done||WEXITSTATUS(status))printf("  leave the old root: step %d\n",done?WEXITSTATUS(status):-1);
	check(done&&!WEXITSTATUS(status),"mnt: the old root can be left behind after pivot_root");
	rmdir(root);
}

void test_namespace(void){
	printf("ktest: namespace\n");
	test_uts_isolation();
	test_ipc_isolation();
	test_pidfd();
	test_waitid();
	test_waitid_transitions();
	test_nsfs();
	test_setns();
	test_unsupported_namespaces();
	test_namespace_capabilities();
	test_url_mount_authorization();
	test_url_cache_authorization();
	test_pid_setns_ancestry();
	test_pid_namespace();
	test_procfs_pid_namespace();
	test_pid_namespace_init_death();
	test_cgroup_isolation();
	test_mount_isolation();
	test_mount_bind();
	test_mount_file_alias();
	test_mount_tree();
	test_mount_move();
	test_mount_moved_bind();
	test_mount_prune();
	test_mount_pivot();
	test_mount_pivot_detach();
	test_mount_propagation();
	test_mount_flags();
	test_time_isolation();
	test_fs_context();
}

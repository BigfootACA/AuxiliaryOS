/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * execve must detach state shared with processes that are not its threads.
 */
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<sched.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/wait.h>
#include<sys/pidfd.h>
#include<syscall.h>

extern void ktest_check(bool ok,const char*what);
extern char**environ;
extern int __clone(
	int(*fn)(void*),void*stack,uintn_t flags,void*arg,
	int*parent_tid,void*tls,int*child_tid
);
#define check ktest_check
#define EXEC_FILES_PATH "/tmp/ktest-review-exec-files"
#define EXEC_PID_PATH "/tmp/ktest-review-exec-pid"
#define EXEC_RACE_A "/tmp/ktest-review-exec-race-a"
#define EXEC_RACE_B "/tmp/ktest-review-exec-race-b"

struct exec_pid_fds{
	int ready[2];
};
#ifndef CLONE_VM
#define CLONE_VM 0x00000100UL
#endif
#ifndef CLONE_SIGHAND
#define CLONE_SIGHAND 0x00000800UL
#endif
#ifndef CLONE_THREAD
#define CLONE_THREAD 0x00010000UL
#endif

static int reap_child_timeout(pid_t pid,int*status,unsigned timeout_ms){
	struct timespec pause={.tv_nsec=10000000};
	for(unsigned elapsed=0;elapsed<timeout_ms;elapsed+=10){
		pid_t done=waitpid(pid,status,WNOHANG);
		if(done==pid)return 0;
		if(done<0&&errno!=EINTR)return -1;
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

static int wait_child_status(pid_t pid,int*status,unsigned timeout_ms){
	struct timespec pause={.tv_nsec=10000000};
	for(unsigned elapsed=0;elapsed<timeout_ms;elapsed+=10){
		pid_t done=waitpid(pid,status,WNOHANG);
		if(done==pid)return 0;
		if(done<0&&errno!=EINTR&&errno!=ECHILD)return -1;
		nanosleep(&pause,NULL);
	}
	return -1;
}

static bool poll_readable(int fd,unsigned timeout_ms){
	struct pollfd event={.fd=fd,.events=POLLIN};
	return poll(&event,1,(int)timeout_ms)==1&&(event.revents&POLLIN);
}

struct exec_files_fds{
	int ready[2],ctl[2];
};

static int exec_files_child(void*argument){
	struct exec_files_fds*fds=argument;
	int fd,flags;
	char byte;
	fd=open(EXEC_FILES_PATH,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	if(fd<0)_exit(10);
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

static int exec_files_parent(void){
	static char stack[65536];
	char child_text[32],ctl_text[32];
	char*argv[]={"ktest","--review-exec-files-after",child_text,ctl_text,NULL};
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

int review_exec_files_after(const char*child_text,const char*ctl_text){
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

static int exec_sighand_parent(void){
	static char stack[65536];
	char child_text[32];
	char*argv[]={"ktest","--review-exec-sighand-after",child_text,NULL};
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

int review_exec_sighand_after(const char*child_text){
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

static int run_exec_probe(int(*probe)(void),const char*what){
	int status=0;
	pid_t child=fork();
	if(!child){
		signal(SIGPIPE,SIG_IGN);
		_exit(probe());
	}
	if(child<0||wait_child_status(child,&status,10000)){
		printf("review-exec wait for child failed\n");
		status=1;
	}
	else if(WIFEXITED(status))status=WEXITSTATUS(status);
	else {
		printf("review-exec probe signaled=%d signal=%d\n",
			WIFSIGNALED(status)?1:0,WTERMSIG(status));
		status=1;
	}
	if(status)printf("review-exec probe exited with %d\n",status);
	check(status==0,what);
	return status;
}

void test_review_exec_files(void){
	run_exec_probe(exec_files_parent,
		"exec keeps a CLONE_FILES peer's close-on-exec descriptor");
}

void test_review_exec_sighand(void){
	run_exec_probe(exec_sighand_parent,
		"exec keeps a CLONE_SIGHAND peer's signal disposition");
}

#if WORD_SIZE==4
#define REVIEW_SYS_GETTID 224
#elif defined(__x86_64__)
#define REVIEW_SYS_GETTID 186
#else
#define REVIEW_SYS_GETTID 178
#endif

static int exec_tid(void){
	return (int)syscall(REVIEW_SYS_GETTID,0,0,0,0,0,0);
}

int review_exec_pid_after(const char*file,const char*ready_text){
	char*end=NULL;
	uint32_t ids[3]={getpid(),exec_tid(),getppid()};
	struct timespec pause={.tv_sec=3};
	int fd,ready;
	ready=(int)strtol(ready_text,&end,10);
	if(ready<0)return 2;
	fd=open(file,O_WRONLY|O_CREAT|O_TRUNC,0600);
	if(fd<0||write(fd,ids,sizeof(ids))!=(ssize_t)sizeof(ids))return 3;
	close(fd);
	if(write(ready,"r",1)!=1)return 4;
	close(ready);
	nanosleep(&pause,NULL);
	return 0;
}

int review_exec_race_after(const char*file){
	uint32_t ids[2]={getpid(),exec_tid()};
	struct timespec pause={.tv_sec=2};
	int fd=open(file,O_WRONLY|O_CREAT|O_TRUNC,0600);
	if(fd<0||write(fd,ids,sizeof(ids))!=(ssize_t)sizeof(ids))return 1;
	close(fd);
	nanosleep(&pause,NULL);
	return 0;
}

// one image of the target of exec_signal_parent: says it runs, and is replaced by the next
int review_exec_signal_loop(const char*fd_text){
	char*argv[]={"ktest","--review-exec-signal-loop",(char*)fd_text,NULL};
	int fd=(int)strtol(fd_text,NULL,10);
	ssize_t done;
	do done=write(fd,"x",1);
	while(done<0&&errno==EINTR);
	if(done!=1)return 2;
	do execve("/usr/bin/ktest",argv,environ);
	while(errno==EINTR);
	return 3;
}

static int exec_pid_thread(void*argument){
	struct exec_pid_fds*fds=argument;
	char ready_text[32];
	char*argv[5];
	snprintf(ready_text,sizeof(ready_text),"%d",fds->ready[1]);
	argv[0]="ktest";
	argv[1]="--review-exec-pid-after";
	argv[2]=EXEC_PID_PATH;
	argv[3]=ready_text;
	argv[4]=NULL;
	execve("/usr/bin/ktest",argv,environ);
	return 6;
}

static int exec_pid_parent(void){
	static char stack[65536];
	struct exec_pid_fds fds={{-1,-1}};
	uint32_t ids[3]={0};
	int go[2]={-1,-1};
	int pidfd=-1,pidfile=-1,flags,status=0,result=0,reaped=0;
	char byte;
	pid_t child=-1;
	struct pollfd event;
	(void)unlink(EXEC_PID_PATH);
	if(pipe(go)||pipe(fds.ready))return 2;
	child=fork();
	if(child<0)return 3;
	if(!child){
		close(go[1]);
		close(fds.ready[0]);
		if(read(go[0],&byte,1)!=1)_exit(4);
		close(go[0]);
		int tid=__clone(exec_pid_thread,stack+sizeof(stack),
			CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD,
			&fds,NULL,NULL,NULL);
		if(tid<0)_exit(5);
		for(;;pause());
	}
	close(go[0]);
	close(fds.ready[1]);
	pidfd=pidfd_open(child,0);
	if(pidfd<0||write(go[1],"g",1)!=1){result=5;goto out;}
	close(go[1]);
	go[1]=-1;
	if(!poll_readable(fds.ready[0],5000)){result=6;goto out;}
	close(fds.ready[0]);
	fds.ready[0]=-1;
	pidfile=open(EXEC_PID_PATH,O_RDONLY);
	if(pidfile<0||read(pidfile,&ids,sizeof(ids))!=(ssize_t)sizeof(ids)){
		result=7;
		goto out;
	}
	close(pidfile);
	pidfile=-1;
	event=(struct pollfd){.fd=pidfd,.events=POLLIN};
	flags=poll(&event,1,100);
	if(flags||(event.revents&POLLIN)){result=9;goto out;}
	if(waitpid(child,&status,WNOHANG)!=0){result=10;goto out;}
	event=(struct pollfd){.fd=pidfd,.events=POLLIN};
	if(poll(&event,1,5000)!=1||!(event.revents&POLLIN)){result=13;goto out;}
	if(waitpid(child,&status,WNOHANG)!=child){result=11;goto out;}
	reaped=1;
	if(!WIFEXITED(status)||WEXITSTATUS(status))result=12;
	if(ids[0]!=(uint32_t)child||ids[1]!=(uint32_t)child)result=14;
	if(ids[2]!=(uint32_t)getpid())result=15;
out:
	if(child>0&&!reaped){
		if(waitpid(child,&status,WNOHANG)!=child){
			kill(child,SIGKILL);
			(void)wait_child_timeout(child,&status,2000);
		}
	}
	if(fds.ready[0]>=0)close(fds.ready[0]);
	if(go[1]>=0)close(go[1]);
	if(pidfd>=0)close(pidfd);
	if(pidfile>=0)close(pidfile);
	(void)unlink(EXEC_PID_PATH);
	return result;
}

static int exec_waitid_child(struct exec_pid_fds*fds){
	static char stack[65536];
	struct timespec delay={.tv_nsec=100000000};
	int tid;
	if(write(fds->ready[1],"r",1)!=1)_exit(10);
	nanosleep(&delay,NULL);
	tid=__clone(exec_pid_thread,stack+sizeof(stack),
		CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD,
		fds,NULL,NULL,NULL);
	if(tid<0)_exit(11);
	for(;;)pause();
}

static int exec_waitid_parent(void){
	struct exec_pid_fds fds={{-1,-1}};
	siginfo_t info;
	int pidfd=-1,status=0,result=0,reaped=0;
	char byte;
	pid_t child=-1;
	if(pipe(fds.ready))return 2;
	child=fork();
	if(child<0)return 3;
	if(!child){
		close(fds.ready[0]);
		_exit(exec_waitid_child(&fds));
	}
	close(fds.ready[1]);
	fds.ready[1]=-1;
	pidfd=pidfd_open(child,0);
	if(pidfd<0||!poll_readable(fds.ready[0],2000)||
		read(fds.ready[0],&byte,1)!=1){
		result=4;
		goto out;
	}
	memzero(&info,sizeof(info));
	if(waitid(P_PIDFD,pidfd,&info,WEXITED|WNOWAIT)!=0){
		result=5;
		goto out;
	}
	if(info.si_pid!=child||info.si_code!=CLD_EXITED||info.si_status){
		result=6;
		goto out;
	}
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status)){
		result=7;
		goto out;
	}
	reaped=1;
out:
	if(child>0&&!reaped){
		if(waitpid(child,&status,WNOHANG)!=child){
			kill(child,SIGKILL);
			(void)wait_child_timeout(child,&status,2000);
		}
	}
	if(fds.ready[0]>=0)close(fds.ready[0]);
	if(pidfd>=0)close(pidfd);
	return result;
}

struct exec_double_fds{
	int go[2],first[2],control[2],final[2];
};

static int exec_double_final_thread(void*argument){
	int ready=*(int*)argument;
	char ready_text[32];
	char*argv[3];
	snprintf(ready_text,sizeof(ready_text),"%d",ready);
	argv[0]="ktest";
	argv[1]="--review-exec-double-final";
	argv[2]=ready_text;
	execve("/usr/bin/ktest",argv,environ);
	return 6;
}

static int exec_double_first_thread(void*argument){
	struct exec_double_fds*fds=argument;
	char first_text[32],control_text[32],final_text[32];
	char*argv[5];
	snprintf(first_text,sizeof(first_text),"%d",fds->first[1]);
	snprintf(control_text,sizeof(control_text),"%d",fds->control[0]);
	snprintf(final_text,sizeof(final_text),"%d",fds->final[1]);
	argv[0]="ktest";
	argv[1]="--review-exec-double-after";
	argv[2]=first_text;
	argv[3]=control_text;
	argv[4]=final_text;
	execve("/usr/bin/ktest",argv,environ);
	return 7;
}

int review_exec_double_final_after(const char*ready_text){
	char*end=NULL;
	struct timespec pause={.tv_sec=3};
	int ready=(int)strtol(ready_text,&end,10);
	if(ready<0||write(ready,"r",1)!=1)return 2;
	close(ready);
	nanosleep(&pause,NULL);
	return 0;
}

int review_exec_double_after(
	const char*first_text,const char*control_text,const char*final_text
){
	static char stack[65536];
	static int final_ready;
	char*end=NULL;
	char byte;
	int first=(int)strtol(first_text,&end,10);
	int control=(int)strtol(control_text,&end,10);
	final_ready=(int)strtol(final_text,&end,10);
	if(first<0||control<0||final_ready<0)return 2;
	if(write(first,"r",1)!=1||!poll_readable(control,5000)||
		read(control,&byte,1)!=1)return 3;
	if(__clone(exec_double_final_thread,stack+sizeof(stack),
		CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD,
		&final_ready,NULL,NULL,NULL)<0)return 4;
	for(;;)pause();
}

static int exec_double_child(struct exec_double_fds*fds){
	static char stack[65536];
	char byte;
	close(fds->go[1]);
	close(fds->first[0]);
	close(fds->control[1]);
	close(fds->final[0]);
	if(read(fds->go[0],&byte,1)!=1)_exit(4);
	close(fds->go[0]);
	if(__clone(exec_double_first_thread,stack+sizeof(stack),
		CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD,
		fds,NULL,NULL,NULL)<0)_exit(5);
	for(;;)pause();
}

static int exec_double_parent(void){
	struct exec_double_fds fds={
		.go={-1,-1},.first={-1,-1},.control={-1,-1},.final={-1,-1},
	};
	struct pollfd event;
	siginfo_t info;
	int pidfd=-1,status=0,result=0,reaped=0;
	char byte;
	pid_t child=-1;
	if(pipe(fds.go)||pipe(fds.first)||pipe(fds.control)||pipe(fds.final))
		return 2;
	child=fork();
	if(child<0)return 3;
	if(!child)_exit(exec_double_child(&fds));
	close(fds.go[0]);fds.go[0]=-1;
	close(fds.first[1]);fds.first[1]=-1;
	close(fds.control[0]);fds.control[0]=-1;
	close(fds.final[1]);fds.final[1]=-1;
	pidfd=pidfd_open(child,0);
	if(pidfd<0||write(fds.go[1],"g",1)!=1){result=5;goto out;}
	close(fds.go[1]);fds.go[1]=-1;
	if(!poll_readable(fds.first[0],5000)||read(fds.first[0],&byte,1)!=1){
		result=6;
		goto out;
	}
	close(fds.first[0]);fds.first[0]=-1;
	event=(struct pollfd){.fd=pidfd,.events=POLLIN};
	if(poll(&event,1,0)!=0||event.revents){result=7;goto out;}
	if(pidfd_send_signal(pidfd,0,NULL,0)){result=8;goto out;}
	memzero(&info,sizeof(info));
	if(waitid(P_PIDFD,pidfd,&info,WEXITED|WNOHANG)!=0||info.si_signo){
		result=9;
		goto out;
	}
	if(write(fds.control[1],"g",1)!=1){result=10;goto out;}
	close(fds.control[1]);fds.control[1]=-1;
	if(!poll_readable(fds.final[0],5000)||read(fds.final[0],&byte,1)!=1){
		result=11;
		goto out;
	}
	close(fds.final[0]);fds.final[0]=-1;
	event=(struct pollfd){.fd=pidfd,.events=POLLIN};
	if(poll(&event,1,0)!=0||event.revents){result=12;goto out;}
	if(pidfd_send_signal(pidfd,0,NULL,0)){result=13;goto out;}
	memzero(&info,sizeof(info));
	if(waitid(P_PIDFD,pidfd,&info,WEXITED|WNOHANG)!=0||info.si_signo){
		result=14;
		goto out;
	}
	if(pidfd_send_signal(pidfd,SIGTERM,NULL,0)){result=15;goto out;}
	event=(struct pollfd){.fd=pidfd,.events=POLLIN};
	if(poll(&event,1,5000)!=1||!(event.revents&POLLIN)){result=16;goto out;}
	memzero(&info,sizeof(info));
	if(waitid(P_PIDFD,pidfd,&info,WEXITED|WNOWAIT)!=0||
		info.si_pid!=child||info.si_code!=CLD_KILLED||info.si_status!=SIGTERM){
		result=17;
		goto out;
	}
	if(waitpid(child,&status,0)!=child||!WIFSIGNALED(status)||
		WTERMSIG(status)!=SIGTERM){
		result=18;
		goto out;
	}
	reaped=1;
out:
	if(child>0&&!reaped){
		if(waitpid(child,&status,WNOHANG)!=child){
			kill(child,SIGKILL);
			(void)wait_child_timeout(child,&status,2000);
		}
	}
	if(fds.go[0]>=0)close(fds.go[0]);
	if(fds.go[1]>=0)close(fds.go[1]);
	if(fds.first[0]>=0)close(fds.first[0]);
	if(fds.first[1]>=0)close(fds.first[1]);
	if(fds.control[0]>=0)close(fds.control[0]);
	if(fds.control[1]>=0)close(fds.control[1]);
	if(fds.final[0]>=0)close(fds.final[0]);
	if(fds.final[1]>=0)close(fds.final[1]);
	if(pidfd>=0)close(pidfd);
	return result;
}

void test_review_exec_pid(void){
	run_exec_probe(exec_pid_parent,
		"non-leader exec takes over the process PID and pidfd");
	run_exec_probe(exec_waitid_parent,
		"waitid follows a pidfd across non-leader exec");
	run_exec_probe(exec_double_parent,
		"pidfds follow two non-leader exec successors");
}

struct exec_race_state{
	volatile int start;
	volatile int ready;
};

struct exec_race_arg{
	struct exec_race_state*state;
	int marker;
};

static int exec_race_thread(void*argument){
	struct exec_race_arg*arg=argument;
	struct exec_race_state*state=arg->state;
	char*argv[4];
	__atomic_add_fetch(&state->ready,1,__ATOMIC_SEQ_CST);
	while(!__atomic_load_n(&state->start,__ATOMIC_ACQUIRE))sched_yield();
	argv[0]="ktest";
	argv[1]="--review-exec-race-after";
	argv[2]=arg->marker?EXEC_RACE_B:EXEC_RACE_A;
	argv[3]=NULL;
	execve("/usr/bin/ktest",argv,environ);
	return 7;
}

static int exec_race_child(void){
	static char stack_a[65536],stack_b[65536];
	struct exec_race_state state={0};
	struct exec_race_arg arg_a={&state,0},arg_b={&state,1};
	pid_t first,second;
	first=__clone(exec_race_thread,stack_a+sizeof(stack_a),
		CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD,
		&arg_a,NULL,NULL,NULL);
	second=__clone(exec_race_thread,stack_b+sizeof(stack_b),
		CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD,
		&arg_b,NULL,NULL,NULL);
	if(first<0||second<0)return 8;
	while(__atomic_load_n(&state.ready,__ATOMIC_ACQUIRE)<2)sched_yield();
	__atomic_store_n(&state.start,1,__ATOMIC_RELEASE);
	for(;;)pause();
}

static bool exec_race_read(const char*path,uint32_t ids[2]){
	int fd=open(path,O_RDONLY);
	bool ok=false;
	if(fd>=0&&read(fd,ids,sizeof(uint32_t)*2)==(ssize_t)(sizeof(uint32_t)*2))
		ok=true;
	if(fd>=0)close(fd);
	return ok;
}

static int exec_race_parent(void){
	struct pollfd event;
	uint32_t ids_a[2]={0},ids_b[2]={0};
	int go[2]={-1,-1},pidfd=-1,status=0,result=0;
	bool a,b,owner=false,exited=false;
	pid_t child;
	char byte;
	(void)unlink(EXEC_RACE_A);
	(void)unlink(EXEC_RACE_B);
	if(pipe(go))return 2;
	child=fork();
	if(child<0)return 3;
	if(!child){
		close(go[1]);
		if(read(go[0],&byte,1)!=1)_exit(4);
		close(go[0]);
		_exit(exec_race_child());
	}
	close(go[0]);
	pidfd=pidfd_open(child,0);
	if(pidfd<0||write(go[1],"g",1)!=1){result=5;goto out;}
	close(go[1]);go[1]=-1;
	event=(struct pollfd){.fd=pidfd,.events=POLLIN};
	if(poll(&event,1,15000)!=1||!(event.revents&POLLIN)){
		result=6;
		goto out;
	}
	if(waitpid(child,&status,WNOHANG)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0)exited=true;
	a=exec_race_read(EXEC_RACE_A,ids_a);
	b=exec_race_read(EXEC_RACE_B,ids_b);
	if(a&&!b)owner=ids_a[0]==(uint32_t)child&&ids_a[1]==(uint32_t)child;
	if(b&&!a)owner=ids_b[0]==(uint32_t)child&&ids_b[1]==(uint32_t)child;
	if(a==b)result|=1;
	if(!owner)result|=2;
	if(!exited)result|=4;
	check(a!=b,"concurrent exec leaves one running image");
	check(owner,"concurrent exec leaves one process owner");
	check(exited,"concurrent exec keeps the pidfd on the surviving process");
out:
	if(child>0&&!exited){
		kill(child,SIGKILL);
		(void)waitpid(child,&status,0);
	}
	if(go[1]>=0)close(go[1]);
	if(pidfd>=0)close(pidfd);
	(void)unlink(EXEC_RACE_A);
	(void)unlink(EXEC_RACE_B);
	return result;
}

void test_review_exec_race(void){
	run_exec_probe(exec_race_parent,
		"concurrent exec leaves one owner and one running image");
}

#define EXEC_SIGNAL_ROUNDS 4
#define EXEC_SIGNAL_MS 1000

static uint64_t exec_signal_now(void){
	struct timespec ts={0};
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

/*
 * Signal a process that does nothing but exec itself, from two others at
 * once. Each exec drops the handlers a signal on its way looks at; SIGSTOP
 * writes to them as well.
 */
static int exec_signal_round(void){
	struct pollfd event;
	char text[16],bytes[64];
	int fds[2],status=0,result=0;
	unsigned images=0;
	uint64_t now,last,until;
	pid_t target,helper;
	if(pipe(fds))return 2;
	target=fork();
	if(!target){
		close(fds[0]);
		// stays ignored in every image
		signal(SIGUSR1,SIG_IGN);
		snprintf(text,sizeof(text),"%d",fds[1]);
		_exit(review_exec_signal_loop(text));
	}
	close(fds[1]);
	if(target<0){close(fds[0]);return 3;}
	// it ignores SIGUSR1 once it has written
	if(!poll_readable(fds[0],2000)){
		kill(target,SIGKILL);
		(void)reap_child_timeout(target,&status,1000);
		close(fds[0]);
		return 4;
	}
	helper=fork();
	if(!helper)for(;;)kill(target,SIGUSR1);
	if(helper<0)result=5;
	event=(struct pollfd){.fd=fds[0],.events=POLLIN};
	last=exec_signal_now();
	until=last+EXEC_SIGNAL_MS;
	while(!result&&(now=exec_signal_now())<until){
		if(kill(target,SIGUSR1))result=6;
		// not every time, which would leave it no time to run
		if(now!=last&&(kill(target,SIGSTOP)||kill(target,SIGCONT)))result=6;
		last=now;
		if(poll(&event,1,0)<=0)continue;
		ssize_t got=read(fds[0],bytes,sizeof(bytes));
		if(got<=0)result=7;
		else images+=(unsigned)got;
	}
	// the target is reaped last, so the helper never signals another process
	if(helper>0){
		kill(helper,SIGKILL);
		if(reap_child_timeout(helper,&status,1000)&&!result)result=8;
	}
	kill(target,SIGKILL);
	if(reap_child_timeout(target,&status,1000)){
		if(!result)result=9;
	}else if(!result&&(!WIFSIGNALED(status)||WTERMSIG(status)!=SIGKILL))result=10;
	// the first is from before there were any signals
	if(!result&&images<2)result=11;
	close(fds[0]);
	return result;
}

static int exec_signal_parent(void){
	int result=0;
	for(int i=0;i<EXEC_SIGNAL_ROUNDS&&!result;i++)result=exec_signal_round();
	return result;
}

void test_review_exec_signal(void){
	run_exec_probe(exec_signal_parent,
		"signals reach a process that execs over and over");
}

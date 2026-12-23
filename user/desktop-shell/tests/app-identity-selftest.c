#include"app-identity-selftest.h"
#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<pty.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/syscall.h>
#include<sys/uio.h>
#include<sys/wait.h>
#include<termios.h>
#include<unistd.h>
#define CAP_VERSION 0x20080522U
#define CAP_DAC_OVERRIDE 1
#define CAP_KILL 5
#define CAP_SYS_PTRACE 19
#define CAP_SYS_NICE 23
#define CAP_SYS_RESOURCE 24
#define PTRACE_ATTACH 16
#ifndef SYS_tgkill
#if defined(__x86_64__)
#define SYS_tgkill 234
#else
#define SYS_tgkill 131
#endif
#endif
#define APP_UID 1001
#define WHO_APP 1U
#define WHO_PTRACE 2U
#define WHO_ROOT 4U
#define WHO_LAUNCHER 8U
#define WHO_KILL 16U
#define WHO_RESOURCE 32U
#define WHO_DAC 64U

struct app_target{
	pid_t pid;
	int stop;
	bool peer_ok;
};

static unsigned failures;
static const char*hold_path;
static volatile int target_value=0x1234;

static void check(bool condition,const char*message){
	if(condition){
		printf("pass: %s\n",message);
		return;
	}
	failures++;
	printf("FAIL: %s\n",message);
}

static bool expect_result(const char*what,long result,long expected){
	if(result==expected)return true;
	fprintf(stderr,"app identity: %s returned %ld, expected %ld (errno=%d)\n",
		what,result,expected,errno);
	return false;
}

static bool child_ok(pid_t child){
	int status=0;
	pid_t waited;
	if(child<0)return false;
	do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
	if(waited==child&&WIFEXITED(status)&&!WEXITSTATUS(status))return true;
	fprintf(stderr,"app identity: child %d wait=%d status=%#x errno=%d\n",
		(int)child,(int)waited,status,errno);
	return false;
}

static bool caps_only(uint64_t bits){
	struct{uint32_t version;int32_t pid;}header={CAP_VERSION,0};
	struct{uint32_t effective,permitted,inheritable;}caps[2]={
		{(uint32_t)bits,(uint32_t)bits,0},
		{(uint32_t)(bits>>32),(uint32_t)(bits>>32),0},
	};
	return syscall(SYS_capset,&header,caps,0,0,0,0)==0;
}

static bool drop_role(void){
	return prctl(PR_AUX_SET_EXEC_ROLE,(unsigned long)AUX_ROLE_NONE,0UL,0UL,0UL)==0;
}

static bool become_app(unsigned who){
	if(who&WHO_APP&&prctl(PR_AUX_SET_APP_IDENTITY,0UL,0UL,0UL,0UL))return false;
	if(!(who&WHO_LAUNCHER)&&!drop_role())return false;
	if(!(who&WHO_ROOT)){
		if((who&(WHO_PTRACE|WHO_KILL))&&
			prctl(PR_SET_KEEPCAPS,1UL,0UL,0UL,0UL))return false;
		if(setresgid(APP_UID,APP_UID,APP_UID)||setresuid(APP_UID,APP_UID,APP_UID))return false;
	}
	return caps_only((who&WHO_PTRACE?UINT64_C(1)<<CAP_SYS_PTRACE:0)|
		(who&WHO_KILL?UINT64_C(1)<<CAP_KILL:0)|
		(who&WHO_DAC?UINT64_C(1)<<CAP_DAC_OVERRIDE:0)|
		(who&WHO_RESOURCE?UINT64_C(1)<<CAP_SYS_NICE|UINT64_C(1)<<CAP_SYS_RESOURCE:0));
}

static bool access_all(pid_t target,uintptr_t address,bool allowed,bool root){
	static const char*root_nodes[]={"mem","maps"};
	static const char*user_nodes[]={"maps","environ"};
	const char**nodes=root?root_nodes:user_nodes;
	char path[64];
	bool ok=true;
	if(address){
		int value=0x5678;
		struct iovec local={&value,sizeof(value)};
		struct iovec remote={(void*)address,sizeof(value)};
		long expected=allowed?(long)sizeof(value):-EPERM;
		if(!expect_result("process_vm_readv",syscall(SYS_process_vm_readv,
			target,&local,1,&remote,1,0UL),expected))ok=false;
		if(!expect_result("process_vm_writev",syscall(SYS_process_vm_writev,
			target,&local,1,&remote,1,0UL),expected))ok=false;
	}
	if(!expect_result("ptrace attach",syscall(SYS_ptrace,PTRACE_ATTACH,target,0,0,0,0),
		allowed?-EOPNOTSUPP:-EPERM))ok=false;
	for(unsigned node=0;node<2;node++){
		int fd,error;
		snprintf(path,sizeof(path),"/proc/%d/%s",(int)target,nodes[node]);
		fd=open(path,O_RDONLY);
		error=errno;
		if(fd>=0)close(fd);
		if(!expect_result(path,fd<0?-error:0,allowed?0:-EACCES))ok=false;
	}
	return ok;
}

static bool signal_all(pid_t target,bool allowed){
	static const int denied_signals[]={SIGCONT,SIGSTOP,SIGKILL};
	static const int allowed_signals[]={0,SIGCONT};
	const int*signals=allowed?allowed_signals:denied_signals;
	unsigned count=allowed?sizeof(allowed_signals)/sizeof(*allowed_signals):sizeof(denied_signals)/sizeof(*denied_signals);
	long expected=allowed?0:-EPERM;
	long pidfd=syscall(SYS_pidfd_open,(long)target,0UL);
	bool ok=pidfd>=0;
	for(unsigned i=0;i<count;i++){
		long sig=signals[i];
		if(!expect_result("kill",syscall(SYS_kill,(long)target,sig),expected))ok=false;
		if(!expect_result("tgkill",syscall(SYS_tgkill,(long)target,(long)target,sig),expected))ok=false;
		if(pidfd>=0&&!expect_result("pidfd_send_signal",syscall(SYS_pidfd_send_signal,pidfd,sig,0UL,0UL),expected))ok=false;
		if(!expect_result("kill of the process group",syscall(SYS_kill,-(long)target,sig),expected))ok=false;
	}
	if(pidfd>=0)close((int)pidfd);
	return ok;
}

/* Everything is set to what it already is, so a refusal is the only change to see. */
static bool resource_all(pid_t target,bool allowed){
	struct{
		uint32_t size,policy;
		uint64_t flags;
		int32_t nice;
		uint32_t priority;
		uint64_t runtime,deadline,period;
	}attr={.size=48};
	struct{uint64_t cur,max;}limit={0};
	uint64_t mask[16]={0};
	int param=0;
	long expected=allowed?0:-EPERM,pid=target;
	long size=syscall(SYS_sched_getaffinity,pid,(long)sizeof(mask),mask);
	bool ok=expect_result("sched_getscheduler",syscall(SYS_sched_getscheduler,pid),0);
	errno=0;
	attr.nice=getpriority(PRIO_PROCESS,(id_t)target);
	if(errno||size<=0){
		fprintf(stderr,"app identity: getpriority errno=%d, sched_getaffinity %ld\n",errno,size);
		return false;
	}
	if(!expect_result("setpriority",setpriority(PRIO_PROCESS,(id_t)target,attr.nice)?-errno:0,expected))ok=false;
	if(!expect_result("sched_setaffinity",syscall(SYS_sched_setaffinity,pid,size,mask),expected))ok=false;
	if(!expect_result("sched_setparam",syscall(SYS_sched_setparam,pid,&param),expected))ok=false;
	if(!expect_result("sched_setscheduler",syscall(SYS_sched_setscheduler,pid,0L,&param),expected))ok=false;
	if(!expect_result("sched_setattr",syscall(SYS_sched_setattr,pid,&attr,0L),expected))ok=false;
	if(!expect_result("prlimit read",syscall(SYS_prlimit64,pid,(long)RLIMIT_NOFILE,0L,&limit),expected))ok=false;
	if(!allowed)limit.cur=limit.max=1;
	if(!expect_result("prlimit write",syscall(SYS_prlimit64,pid,(long)RLIMIT_NOFILE,&limit,0L),expected))ok=false;
	return ok;
}

static bool caller_probe(pid_t target,uintptr_t address,unsigned who,bool allowed){
	return become_app(who)&&access_all(target,address,allowed,who&WHO_ROOT);
}

static bool signal_probe(pid_t target,unsigned who,bool allowed){
	return become_app(who)&&signal_all(target,allowed);
}

static bool resource_probe(pid_t target,unsigned who,bool allowed){
	return become_app(who)&&resource_all(target,allowed);
}

static bool app_target_run(unsigned who,bool peer,int ready,int stop){
	char byte,report='x';
	if(setsid()<0||!become_app(who)||prctl(PR_SET_DUMPABLE,1UL,0UL,0UL,0UL))return false;
	if(peer){
		pid_t child=fork();
		if(child==0)_exit(access_all(getppid(),(uintptr_t)&target_value,true,who&WHO_ROOT)&&signal_all(getppid(),true)&&
			resource_all(getppid(),true)?0:120);
		if(!child_ok(child))report='f';
	}
	if(write(ready,&report,1)!=1)return false;
	return read(stop,&byte,1)==1;
}

static bool app_target_start(struct app_target*target,unsigned who,bool peer){
	int ready[2],stop[2];
	char byte=0;
	ssize_t got;
	if(pipe(ready))return false;
	if(pipe(stop)){close(ready[0]);close(ready[1]);return false;}
	target->pid=fork();
	if(target->pid==0){
		close(ready[0]);close(stop[1]);
		_exit(app_target_run(who,peer,ready[1],stop[0])?0:120);
	}
	close(ready[1]);close(stop[0]);
	if(target->pid<0){close(ready[0]);close(stop[1]);return false;}
	do got=read(ready[0],&byte,1);while(got<0&&errno==EINTR);
	close(ready[0]);
	target->stop=stop[1];
	target->peer_ok=got==1&&byte=='x';
	return got==1;
}

static bool app_target_stop(struct app_target*target){
	bool ok=write(target->stop,"x",1)==1;
	close(target->stop);
	return child_ok(target->pid)&&ok;
}

static void caller_check(const struct app_target*target,unsigned who,bool allowed,const char*name){
	pid_t child=fork();
	if(child==0)_exit(caller_probe(target->pid,(uintptr_t)&target_value,who,allowed)?0:120);
	check(child_ok(child),name);
}

static void signal_check(const struct app_target*target,unsigned who,bool allowed,const char*name){
	pid_t child=fork();
	if(child==0)_exit(signal_probe(target->pid,who,allowed)?0:120);
	check(child_ok(child),name);
}

static void resource_check(const struct app_target*target,unsigned who,bool allowed,const char*name){
	pid_t child=fork();
	if(child==0)_exit(resource_probe(target->pid,who,allowed)?0:120);
	check(child_ok(child),name);
}

static bool exec_target(int ready,int stop,int go,int result){
	char ready_arg[16],stop_arg[16];
	pid_t peer;
	if(setpgid(0,0)||!become_app(WHO_APP))return false;
	peer=fork();
	if(peer==0){
		char byte;
		bool ok=read(go,&byte,1)==1&&access_all(getppid(),0,true,false)&&signal_all(getppid(),true);
		_exit(write(result,ok?"k":"f",1)==1&&ok?0:120);
	}
	if(peer<0)return false;
	snprintf(ready_arg,sizeof(ready_arg),"%d",ready);
	snprintf(stop_arg,sizeof(stop_arg),"%d",stop);
	char*args[]={(char*)hold_path,"--hold",ready_arg,stop_arg,NULL};
	execv(hold_path,args);
	return false;
}

static void exec_case(void){
	int ready[2],stop[2],go[2],result[2];
	char byte=0;
	pid_t child,other;
	if(pipe(ready)||pipe(stop)||pipe(go)||pipe(result)){
		check(false,"create the pipes of the exec case");
		return;
	}
	child=fork();
	if(child==0)_exit(exec_target(ready[1],stop[0],go[0],result[1])?0:120);
	if(child<0||read(ready[0],&byte,1)!=1){
		check(false,"an application task execs an ordinary program");
		if(child>0)child_ok(child);
		return;
	}
	other=fork();
	if(other==0)_exit(caller_probe(child,0,WHO_APP,false)?0:120);
	check(child_ok(other),"an application identity survives exec against another application");
	other=fork();
	if(other==0)_exit(caller_probe(child,0,WHO_PTRACE,false)?0:120);
	check(child_ok(other),"an application identity survives exec against CAP_SYS_PTRACE without one");
	other=fork();
	if(other==0)_exit(signal_probe(child,WHO_APP,false)?0:120);
	check(child_ok(other),"an application identity survives exec against signals from another application");
	byte=0;
	check(write(go[1],"x",1)==1&&read(result[0],&byte,1)==1&&byte=='k',
		"a process of the application reaches its exec'd task, which an exec made dumpable again");
	check(write(stop[1],"x",1)==1&&child_ok(child),"the exec'd application task ends");
}

static bool terminal_open(const char*path,int expected){
	int fd=open(path,O_RDWR|O_NOCTTY);
	int result=fd<0?-errno:0;
	if(fd>=0)close(fd);
	return expect_result(path,result,expected);
}

/* What a shell in the terminal does: its session, /dev/tty, job control and the descriptor it was given. */
static bool terminal_session(int slave,const char*path){
	return setsid()>=0&&ioctl(slave,TIOCSCTTY,0)==0&&tcsetpgrp(slave,getpgrp())==0&&
		tcgetpgrp(slave)==getpgrp()&&write(slave,"x",1)==1&&
		terminal_open("/dev/tty",0)&&terminal_open(path,0);
}

/* Hands over the terminal's name together with its master. */
static bool terminal_send(int to,char path[64],int master){
	char control[CMSG_SPACE(sizeof(int))]={0};
	struct iovec data={path,64};
	struct msghdr message={
		.msg_iov=&data,.msg_iovlen=1,.msg_control=control,.msg_controllen=sizeof(control),
	};
	struct cmsghdr*header=CMSG_FIRSTHDR(&message);
	header->cmsg_level=SOL_SOCKET;
	header->cmsg_type=SCM_RIGHTS;
	header->cmsg_len=CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(header),&master,sizeof(master));
	return sendmsg(to,&message,0)==64;
}

static int terminal_receive(int from,char path[64]){
	char control[CMSG_SPACE(sizeof(int))]={0};
	struct iovec data={path,64};
	struct msghdr message={
		.msg_iov=&data,.msg_iovlen=1,.msg_control=control,.msg_controllen=sizeof(control),
	};
	struct cmsghdr*header;
	int master=-1;
	if(recvmsg(from,&message,0)!=64)return -1;
	header=CMSG_FIRSTHDR(&message);
	if(header&&header->cmsg_level==SOL_SOCKET&&header->cmsg_type==SCM_RIGHTS&&
		header->cmsg_len==CMSG_LEN(sizeof(int)))memcpy(&master,CMSG_DATA(header),sizeof(master));
	return master;
}

static bool terminal_owner(unsigned who,int ready,int stop){
	int master,slave;
	char path[64]={0},byte;
	pid_t child;
	if(!become_app(who)||openpty(&master,&slave,path,NULL,NULL))return false;
	child=fork();
	if(child==0)_exit(terminal_session(slave,path)?0:120);
	if(!child_ok(child))return false;
	return terminal_send(ready,path,master)&&read(stop,&byte,1)==1;
}

static void terminal_check(const char*path,unsigned who,int expected,const char*name){
	pid_t child=fork();
	if(child==0)_exit(become_app(who)&&terminal_open(path,expected)?0:120);
	check(child_ok(child),name);
}

/* The slave of a passed master: the same terminal as the name, usable, and no path handle. */
static bool terminal_peer(int master,const char*path){
	struct stat named,opened;
	char byte=0;
	int slave=ioctl(master,TIOCGPTPEER,(uintptr_t)(O_RDWR|O_NOCTTY|O_CLOEXEC));
	bool ok;
	if(!expect_result("TIOCGPTPEER",slave<0?-errno:0,0))return false;
	ok=!stat(path,&named)&&!fstat(slave,&opened)&&S_ISCHR(opened.st_mode)&&opened.st_rdev==named.st_rdev&&
		(fcntl(slave,F_GETFL)&(O_ACCMODE|O_PATH))==O_RDWR&&write(slave,"p",1)==1&&read(master,&byte,1)==1;
	close(slave);
	return ok;
}

static void terminal_peer_check(int master,const char*path,unsigned who,const char*name){
	pid_t child=fork();
	if(child==0)_exit(become_app(who)&&terminal_peer(master,path)?0:120);
	check(child_ok(child),name);
}

static void terminal_case(bool app){
	int ready[2],stop[2],master=-1;
	char path[64]={0};
	pid_t child;
	if(socketpair(AF_UNIX,SOCK_STREAM,0,ready)||pipe(stop)){
		check(false,"create the socket and pipe of the terminal case");
		return;
	}
	child=fork();
	if(child==0){
		close(ready[0]);close(stop[1]);
		_exit(terminal_owner(app?WHO_APP:0,ready[1],stop[0])?0:120);
	}
	close(ready[1]);close(stop[0]);
	if(child<0||(master=terminal_receive(ready[0],path))<0){
		check(false,"a terminal works for the processes of who made it");
		if(child>0)child_ok(child);
	}else{
		check(true,"a terminal works for the processes of who made it");
		terminal_peer_check(master,path,WHO_APP,"another application opens the slave of a master it was given");
		terminal_peer_check(master,path,0,"a process without an identity opens the slave of a master it was given");
		if(app){
			terminal_check(path,WHO_APP,-EACCES,
				"another application of the same user cannot open an application's terminal");
			terminal_check(path,0,-EACCES,
				"a same-user process without an identity cannot open an application's terminal");
			terminal_check(path,WHO_ROOT|WHO_DAC,0,
				"CAP_DAC_OVERRIDE opens an application's terminal");
		}else{
			terminal_check(path,WHO_APP,0,
				"an application opens a same-user terminal made without an identity");
			terminal_check(path,0,0,
				"terminals made without an identity keep the ordinary same-user rules");
		}
		check(write(stop[1],"x",1)==1&&child_ok(child),"who made the terminal ends");
		close(master);
	}
	close(ready[0]);close(stop[1]);
}

static bool terminal_without_controlling(void){
	pid_t child=fork();
	if(child==0)
		_exit(setsid()>=0&&become_app(0)&&
			terminal_open("/dev/tty",-ENXIO)?0:120);
	return child_ok(child);
}

static bool identity_needs_role(void){
	if(!drop_role())return false;
	errno=0;
	return prctl(PR_AUX_SET_APP_IDENTITY,0UL,0UL,0UL,0UL)==-1&&errno==EPERM;
}

static bool identity_needs_capability(void){
	if(setresgid(APP_UID,APP_UID,APP_UID)||setresuid(APP_UID,APP_UID,APP_UID))return false;
	errno=0;
	return prctl(PR_AUX_SET_APP_IDENTITY,0UL,0UL,0UL,0UL)==-1&&errno==EPERM;
}

static bool identity_refused_once_set(void){
	if(prctl(PR_AUX_SET_APP_IDENTITY,0UL,0UL,0UL,0UL))return false;
	errno=0;
	if(prctl(PR_AUX_SET_APP_IDENTITY,0UL,0UL,0UL,0UL)!=-1||errno!=EPERM)return false;
	errno=0;
	if(prctl(PR_AUX_SET_APP_IDENTITY,1UL,0UL,0UL,0UL)!=-1||errno!=EPERM)return false;
	if(!drop_role())return false;
	errno=0;
	return prctl(PR_AUX_SET_APP_IDENTITY,0UL,0UL,0UL,0UL)==-1&&errno==EPERM;
}

static void*identity_idle_thread(void*argument){
	char byte;
	return read(*(int*)argument,&byte,1)==1?NULL:argument;
}

static bool identity_single_thread(void){
	pthread_t thread;
	int release[2];
	if(pipe(release))return false;
	if(pthread_create(&thread,NULL,identity_idle_thread,&release[0]))return false;
	errno=0;
	if(prctl(PR_AUX_SET_APP_IDENTITY,0UL,0UL,0UL,0UL)!=-1||errno!=EBUSY)return false;
	return write(release[1],"x",1)==1&&!pthread_join(thread,NULL);
}

static bool identity_not_chosen(void){
	errno=0;
	if(prctl(PR_AUX_SET_APP_IDENTITY,1UL,0UL,0UL,0UL)!=-1||errno!=EINVAL)return false;
	return prctl(PR_AUX_SET_APP_IDENTITY,0UL,0UL,0UL,0UL)==0;
}

int app_identity_hold(int ready,int stop){
	char byte;
	if(write(ready,"x",1)!=1)return 1;
	return read(stop,&byte,1)==1?0:1;
}

unsigned app_identity_selftest(const char*self){
	struct app_target target;
	pid_t child;
	hold_path=self;
	fflush(stdout);
	if(app_target_start(&target,WHO_APP,true)){
		check(target.peer_ok,
			"a process of an application may ptrace, read, signal, schedule and limit another of its own");
		caller_check(&target,WHO_APP,false,
			"another application of the same user cannot ptrace or read an application's memory");
		caller_check(&target,WHO_APP|WHO_PTRACE,false,
			"CAP_SYS_PTRACE does not let another application reach an application");
		caller_check(&target,0,false,
			"a same-user process without an application identity cannot reach an application");
		caller_check(&target,WHO_PTRACE,false,
			"CAP_SYS_PTRACE does not let a process without an identity reach an application");
		caller_check(&target,WHO_ROOT|WHO_PTRACE|WHO_DAC,false,
			"CAP_SYS_PTRACE does not let a root task without the launcher role reach an application");
		caller_check(&target,WHO_ROOT|WHO_PTRACE|WHO_LAUNCHER|WHO_DAC,true,
			"the launcher of an application keeps ordinary access to it");
		signal_check(&target,WHO_APP,false,
			"another application of the same user cannot kill, stop or continue an application");
		signal_check(&target,0,false,
			"a same-user process without an application identity cannot signal an application");
		signal_check(&target,WHO_ROOT,false,
			"a root task without the launcher role cannot signal an application");
		signal_check(&target,WHO_ROOT|WHO_KILL,false,
			"CAP_KILL does not let a root task without the launcher role signal an application");
		signal_check(&target,WHO_APP|WHO_KILL,false,
			"CAP_KILL does not let another application signal an application");
		signal_check(&target,WHO_ROOT|WHO_LAUNCHER,false,
			"a launcher without CAP_KILL cannot signal an application with a different uid");
		signal_check(&target,WHO_ROOT|WHO_LAUNCHER|WHO_KILL,true,
			"the launcher of an application may signal it");
		resource_check(&target,WHO_APP,false,
			"another application of the same user cannot schedule an application or reach its limits");
		resource_check(&target,0,false,
			"a same-user process without an identity cannot schedule an application or reach its limits");
		resource_check(&target,WHO_ROOT|WHO_LAUNCHER,false,
			"a launcher without the capabilities cannot schedule or limit another user's application");
		resource_check(&target,WHO_ROOT|WHO_RESOURCE,true,
			"CAP_SYS_NICE and CAP_SYS_RESOURCE keep root's reach over an application");
		check(app_target_stop(&target),"the application task outlives every refused attempt");
	}else check(false,"start an application task");
	if(app_target_start(&target,0,false)){
		caller_check(&target,WHO_APP,true,
			"an application may reach a same-user task that has no application identity");
		caller_check(&target,0,true,
			"tasks without identities keep the ordinary same-user access rules");
		signal_check(&target,WHO_APP,true,
			"an application may signal a same-user task that has no application identity");
		signal_check(&target,0,true,
			"tasks without identities keep the ordinary same-user signal rules");
		resource_check(&target,WHO_APP,true,
			"an application may schedule and limit a same-user task that has no identity");
		resource_check(&target,0,true,
			"tasks without identities keep the ordinary same-user scheduling and limit rules");
		check(app_target_stop(&target),"the unlabelled task outlives the attempts");
	}else check(false,"start a task without an application identity");
	if(app_target_start(&target,WHO_APP|WHO_ROOT,true)){
		check(target.peer_ok,
			"a process of an application may open the proc memory of, and signal, another of its own");
		caller_check(&target,WHO_APP|WHO_ROOT,false,
			"another application cannot open an application's proc memory");
		caller_check(&target,WHO_APP|WHO_ROOT|WHO_PTRACE,false,
			"CAP_SYS_PTRACE does not open another application's proc memory");
		caller_check(&target,WHO_ROOT,false,
			"a process without an identity cannot open an application's proc memory");
		caller_check(&target,WHO_ROOT|WHO_LAUNCHER,true,
			"the launcher of an application may open its proc memory");
		check(app_target_stop(&target),"the application owner task outlives every refused attempt");
	}else check(false,"start an application owner task");
	if(app_target_start(&target,WHO_ROOT,false)){
		caller_check(&target,WHO_APP|WHO_ROOT,true,
			"an application may open the proc memory of a task without an application identity");
		check(app_target_stop(&target),"the unlabelled owner task outlives the attempt");
	}else check(false,"start an owner task without an application identity");
	exec_case();
	terminal_case(true);
	terminal_case(false);
	check(terminal_without_controlling(),
		"a process without a controlling terminal cannot open /dev/tty");
	child=fork();
	if(child==0)_exit(identity_needs_role()?0:120);
	check(child_ok(child),"an application identity is refused to root without the launcher role");
	child=fork();
	if(child==0)_exit(identity_needs_capability()?0:120);
	check(child_ok(child),"an application identity needs CAP_SETUID even with the launcher role");
	child=fork();
	if(child==0)_exit(identity_not_chosen()?0:120);
	check(child_ok(child),"an application identity is given by the kernel, never chosen by the caller");
	child=fork();
	if(child==0)_exit(identity_refused_once_set()?0:120);
	check(child_ok(child),"an application identity can be neither replaced, chosen again nor cleared");
	child=fork();
	if(child==0)_exit(identity_single_thread()?0:120);
	check(child_ok(child),"an application identity is refused to a process with more than one thread");
	return failures;
}

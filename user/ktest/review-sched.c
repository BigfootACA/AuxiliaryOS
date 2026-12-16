/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Focused syscall regressions for credential transitions and the Linux
 * capability ABI.
 */
#include<errno.h>
#include<poll.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<sched.h>
#include<signal.h>
#include<unistd.h>
#include<syscall.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#ifndef CAP_SETGID
#define CAP_SETGID 6U
#endif
#ifndef CAP_SETUID
#define CAP_SETUID 7U
#endif
#define CAP_VERSION_3 0x20080522U
#define KILLNS_RT_SIGPENDING 136

static int killns_pending(sigset_t*pending){
	return (int)syscall(KILLNS_RT_SIGPENDING,(uintn_t)pending,8,0,0,0,0);
}

static void cap_put(struct __user_cap_data_struct*caps,size_t field,uint64_t value){
	uint32_t*words=(uint32_t*)caps;
	words[field]=(uint32_t)value;
	words[field+3]=(uint32_t)(value>>32);
}

static int cap_read(struct __user_cap_data_struct*caps){
	struct __user_cap_header_struct header={.version=CAP_VERSION_3,.pid=0};
	memset(caps,0,2*sizeof(*caps));
	return capget(&header,caps);
}

static int cap_write_effective(uint64_t effective){
	struct __user_cap_data_struct caps[2];
	struct __user_cap_header_struct header={.version=CAP_VERSION_3};
	if(cap_read(caps))return -1;
	cap_put(caps,0,effective);
	return capset(&header,caps);
}

static int cap_children_status(pid_t pid){
	int status=0;
	if(pid<0||waitpid(pid,&status,0)!=pid)return -1;
	if(!WIFEXITED(status))return -1;
	if(WEXITSTATUS(status))printf("review-sched child exited with %d\n",WEXITSTATUS(status));
	return WEXITSTATUS(status);
}

static int ids_without_caps_child(void){
	gid_t group=1;
	if(cap_write_effective(0))return 10;
	if(setuid(12345)!=-1||errno!=EPERM)return 11;
	if(setgid(12345)!=-1||errno!=EPERM)return 12;
	if(setreuid(0,12345)!=-1||errno!=EPERM)return 13;
	if(setregid(0,12345)!=-1||errno!=EPERM)return 14;
	if(setresuid((uid_t)-1,12345,(uid_t)-1)!=-1||errno!=EPERM)return 15;
	if(setresgid((gid_t)-1,12345,(gid_t)-1)!=-1||errno!=EPERM)return 16;
	if(setgroups(1,&group)!=-1||errno!=EPERM)return 17;
	if(getuid()||geteuid()||getgid()||getegid())return 18;
	return 0;
}

static int ids_with_caps_child(void){
	struct __user_cap_data_struct caps[2];
	struct __user_cap_header_struct header={.version=CAP_VERSION_3};
	gid_t group=1;
	if(prctl(PR_SET_KEEPCAPS,1,0,0,0))return 20;
	if(setresuid(12345,12345,12345))return 21;
	if(cap_read(caps))return 22;
	cap_put(caps,0,UINT64_C(1)<<CAP_SETGID);
	if(capset(&header,caps))return 23;
	if(setgid(54321))return 24;
	if(setregid(54322,54322))return 25;
	if(setresgid(54323,54323,54323))return 26;
	if(setgroups(1,&group))return 27;
	if(cap_write_effective(UINT64_C(1)<<CAP_SETUID))return 28;
	if(setuid(45678))return 29;
	if(setreuid(45679,45679))return 30;
	if(setresuid(45680,45680,45680))return 31;
	return 0;
}

void test_review_ids(void){
	pid_t child=fork();
	if(!child)_exit(ids_without_caps_child());
	check(cap_children_status(child)==0,
		"euid 0 without CAP_SETUID/CAP_SETGID cannot change foreign ids or groups");
	child=fork();
	if(!child)_exit(ids_with_caps_child());
	check(cap_children_status(child)==0,
		"non-root euid with effective CAP_SETUID/CAP_SETGID can change ids and groups");
}

static int killns_sibling(int ready,int go){
	char byte;
	sigset_t pending;
	if(write(ready,"r",1)!=1)_exit(1);
	if(read(go,&byte,1)!=1)_exit(2);
	if(killns_pending(&pending))_exit(3);
	_exit(sigismember(&pending,SIGWINCH)?0:4);
}

static int killns_init(void){
	int ready[2],go[2],status;
	pid_t sibling;
	char byte;
	if(pipe(ready)||pipe(go))return 10;
	sibling=fork();
	if(sibling<0)return 11;
	if(!sibling){
		close(ready[0]);close(go[1]);
		_exit(killns_sibling(ready[1],go[0]));
	}
	close(ready[1]);close(go[0]);
	if(read(ready[0],&byte,1)!=1){kill(sibling,SIGKILL);return 12;}
	if(kill(-1,SIGWINCH)){kill(sibling,SIGKILL);return 13;}
	if(write(go[1],"g",1)!=1){kill(sibling,SIGKILL);return 14;}
	if(waitpid(sibling,&status,0)!=sibling)return 15;
	return WIFEXITED(status)?WEXITSTATUS(status):16;
}

static int killns_outer(void){
	int status;
	pid_t init;
	sigset_t pending;
	if(unshare(CLONE_NEWPID))return 20;
	init=fork();
	if(init<0)return 21;
	if(!init)_exit(killns_init());
	if(waitpid(init,&status,0)!=init)return 22;
	if(killns_pending(&pending))return 23;
	if(sigismember(&pending,SIGWINCH))return 24;
	return WIFEXITED(status)?WEXITSTATUS(status):25;
}

void test_review_killns(void){
	struct sigaction old_action,ignore={.sa_handler=SIG_IGN};
	sigset_t set,old_mask,pending;
	int status;
	pid_t outer;
	bool outer_ok,parent_ok;
	sigemptyset(&set);sigaddset(&set,SIGWINCH);
	if(sigaction(SIGWINCH,NULL,&old_action)||
	   sigprocmask(SIG_BLOCK,&set,&old_mask))return;
	if(killns_pending(&pending))return;
	if(sigismember(&pending,SIGWINCH)){
		sigaction(SIGWINCH,&ignore,NULL);
		sigprocmask(SIG_UNBLOCK,&set,NULL);
		sigprocmask(SIG_BLOCK,&set,NULL);
		sigaction(SIGWINCH,&old_action,NULL);
	}
	outer=fork();
	if(!outer)_exit(killns_outer());
	outer_ok=outer>0&&waitpid(outer,&status,0)==outer&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0;
	parent_ok=!killns_pending(&pending)&&!sigismember(&pending,SIGWINCH);
	check(outer_ok,"kill(-1) in a child PID namespace does not signal parent namespace tasks");
	check(parent_ok,"kill(-1) in a child PID namespace leaves the caller outside the signal set");
	sigprocmask(SIG_SETMASK,&old_mask,NULL);
	sigaction(SIGWINCH,&old_action,NULL);
}

void test_review_killpg(void){
	int ready[2],go[2],result[2],status;
	struct pollfd event;
	pid_t leader,member;
	char byte;
	sigset_t set;
	bool got;
	if(pipe(ready)||pipe(go)||pipe(result))return;
	leader=fork();
	if(leader<0)return;
	if(!leader){
		close(ready[0]);close(go[1]);close(result[0]);
		if(setpgid(0,0))_exit(1);
		member=fork();
		if(member<0)_exit(2);
		if(!member){
			sigemptyset(&set);sigaddset(&set,SIGURG);
			if(sigprocmask(SIG_BLOCK,&set,NULL))_exit(3);
			if(write(ready[1],"r",1)!=1)_exit(4);
			if(read(go[0],&byte,1)!=1)_exit(5);
			sigset_t pending;
			if(killns_pending(&pending))_exit(6);
			byte=sigismember(&pending,SIGURG)?'y':'n';
			if(write(result[1],&byte,1)!=1)_exit(7);
			_exit(0);
		}
		_exit(0);
	}
	close(ready[1]);close(go[0]);close(result[1]);
	(void)waitpid(leader,&status,0);
	event=(struct pollfd){.fd=ready[0],.events=POLLIN};
	if(poll(&event,1,5000)==1)(void)read(ready[0],&byte,1);
	int probe=kill(-leader,0);
	int sent=kill(-leader,SIGURG);
	(void)write(go[1],"g",1);
	event=(struct pollfd){.fd=result[0],.events=POLLIN};
	got=poll(&event,1,5000)==1&&read(result[0],&byte,1)==1&&byte=='y';
	check(probe==0,"kill(-pgid,0) finds a group after its leader is reaped");
	check(sent==0,"kill(-pgid) reaches a group after its leader is reaped");
	check(got,"a member receives kill(-pgid) after the leader is reaped");
	if(!got)kill(-leader,SIGKILL);
	close(ready[0]);close(go[1]);close(result[0]);
}

static int read_byte_timeout(int fd,char*out,int timeout_ms){
	struct pollfd event={.fd=fd,.events=POLLIN};
	if(poll(&event,1,timeout_ms)!=1)return -1;
	return read(fd,out,1)==1?0:-1;
}

static int read_pid_timeout(int fd,pid_t*out,int timeout_ms){
	struct pollfd event={.fd=fd,.events=POLLIN};
	if(poll(&event,1,timeout_ms)!=1)return -1;
	return read(fd,out,sizeof(*out))==(ssize_t)sizeof(*out)?0:-1;
}

static int killpg_ns_dinit(int ready,int go,int result){
	char byte;
	pid_t sibling=fork();
	if(sibling<0)return 1;
	if(!sibling){
		sigset_t set,pending;
		if(setpgid(0,0))_exit(1);
		sigemptyset(&set);sigaddset(&set,SIGURG);
		if(sigprocmask(SIG_BLOCK,&set,NULL))_exit(1);
		if(write(ready,"r",1)!=1)_exit(2);
		if(read(go,&byte,1)!=1)_exit(3);
		if(killns_pending(&pending))_exit(4);
		byte=sigismember(&pending,SIGURG)?'y':'n';
		if(write(result,&byte,1)!=1)_exit(5);
		_exit(0);
	}
	(void)waitpid(sibling,NULL,0);
	return 0;
}

static int killpg_ns_cinit(void){
	int qready[2],qgo[2],tready[2],tgo[2],tresult[2];
	int sready[2],sgo[2],sresult[2],tpid[2],code=0;
	pid_t q,t=-1,dmgr;
	char byte;
	if(pipe(qready)||pipe(qgo)||pipe(tready)||pipe(tgo)||pipe(tresult)||
	   pipe(sready)||pipe(sgo)||pipe(sresult)||pipe(tpid))return 0xff;
	q=fork();
	if(q<0)return 0xff;
	if(!q){
		if(setpgid(0,0))_exit(1);
		if(write(qready[1],"q",1)!=1)_exit(2);
		if(read(qgo[0],&byte,1)!=1)_exit(3);
		t=fork();
		if(t<0)_exit(4);
		if(!t){
			sigset_t set,pending;
			sigemptyset(&set);sigaddset(&set,SIGURG);
			if(sigprocmask(SIG_BLOCK,&set,NULL))_exit(5);
			if(write(tready[1],"r",1)!=1)_exit(6);
			if(read(tgo[0],&byte,1)!=1)_exit(7);
			if(killns_pending(&pending))_exit(8);
			byte=sigismember(&pending,SIGURG)?'y':'n';
			if(write(tresult[1],&byte,1)!=1)_exit(9);
			_exit(0);
		}
		if(write(tpid[1],&t,sizeof(t))!=(ssize_t)sizeof(t))_exit(10);
		_exit(0);
	}
	if(read_byte_timeout(qready[0],&byte,5000))return 0xff;
	dmgr=fork();
	if(dmgr<0)return 0xff;
	if(!dmgr){
		if(unshare(CLONE_NEWPID))_exit(1);
		pid_t dinit=fork();
		if(dinit<0)_exit(2);
		if(!dinit)_exit(killpg_ns_dinit(sready[1],sgo[0],sresult[1]));
		(void)waitpid(dinit,NULL,0);
		_exit(0);
	}
	if(read_byte_timeout(sready[0],&byte,5000))code|=0x80;
	if(write(qgo[1],"g",1)!=1){
		code|=0x40;
		kill(q,SIGKILL);
	}
	if(read_pid_timeout(tpid[0],&t,5000))code|=0x10;
	if(read_byte_timeout(tready[0],&byte,5000)){
		code|=0x20;
		kill(t,SIGKILL);
	}
	(void)waitpid(q,NULL,0);
	if(kill(-2,0))code|=1;
	if(kill(-2,SIGURG))code|=2;
	(void)write(tgo[1],"g",1);
	(void)write(sgo[1],"g",1);
	if(read_byte_timeout(tresult[0],&byte,5000)||byte!='y'){
		code|=4;
		if(t>0)kill(t,SIGKILL);
	}
	if(read_byte_timeout(sresult[0],&byte,5000)||byte!='n')code|=8;
	if(t>0)(void)waitpid(t,NULL,0);
	return code;
}

static int killpg_ns_outer(void){
	int status;
	pid_t init;
	if(unshare(CLONE_NEWPID))return 0xff;
	init=fork();
	if(init<0)return 0xff;
	if(!init)_exit(killpg_ns_cinit());
	if(waitpid(init,&status,0)!=init)return 0xff;
	return WIFEXITED(status)?WEXITSTATUS(status):0xff;
}

void test_review_killpg_ns(void){
	int status,code=0xff;
	pid_t outer=fork();
	if(!outer)_exit(killpg_ns_outer());
	if(outer>0&&waitpid(outer,&status,0)==outer&&WIFEXITED(status))
		code=WEXITSTATUS(status);
	check(!(code&1),"kill(-pgid,0) resolves the caller-namespace group");
	check(!(code&2),"kill(-pgid) resolves the caller-namespace group");
	check(!(code&4),"the caller-namespace member receives kill(-pgid)");
	check(!(code&8),"a nested-namespace task with the same local pgid stays unsignaled");
	check(!(code&0xf0),"the nested namespace test fixtures start");
}

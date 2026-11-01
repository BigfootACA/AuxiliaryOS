/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdc/syscall.h>
#include<sys/wait.h>
#include<sys/uio.h>
#include<sys/prctl.h>
#include<unistd.h>
#define SYS_process_vm_readv 270
#define SYS_process_vm_writev 271
#define SYS_ptrace 117
#define SYS_capset 91
#define CAP_VERSION 0x20080522U
#define CAP_SYS_PTRACE 19
#define PTRACE_ATTACH 16

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

enum target_kind{MATCHING_IDS,MIXED_UIDS,MIXED_GIDS,NONDUMPABLE,PTRACE_CAP};

static bool caps_only(uint32_t bits){
	struct{uint32_t version;int32_t pid;}header={CAP_VERSION,0};
	struct{uint32_t effective,permitted,inheritable;}caps[2]={{bits,bits,0}};
	return syscall(SYS_capset,&header,caps,0,0,0,0)==0;
}

static bool expect_result(const char*what,long result,long expected){
	if(result==expected)return true;
	fprintf(stderr,"security-p0: %s returned %ld, expected %ld (errno=%d)\n",
		what,result,expected,errno);
	return false;
}

static bool child_ok(pid_t child){
	int status=0;
	pid_t waited;
	if(child<0)return false;
	do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
	if(waited==child&&WIFEXITED(status)&&!WEXITSTATUS(status))return true;
	fprintf(stderr,"security-p0: child %d wait=%d status=%#x errno=%d\n",
		(int)child,(int)waited,status,errno);
	return false;
}

static bool process_vm_init(void){
	int value=0;
	struct iovec local={&value,sizeof(value)};
	struct iovec remote={(void*)(uintptr_t)1,sizeof(value)};
	if(setresuid(1003,1003,1003)||!caps_only(0))return false;
	return expect_result("process_vm_writev pid 1",syscall(SYS_process_vm_writev,
		1,&local,1,&remote,1,0),-EPERM);
}

static bool target_probe(bool to_remote,enum target_kind kind){
	volatile int remote_value=0x1234;
	int local_value=0x5678,ready[2],stop[2];
	struct iovec local={&local_value,sizeof(local_value)};
	struct iovec remote={(void*)&remote_value,sizeof(remote_value)};
	bool allowed=kind==MATCHING_IDS||kind==PTRACE_CAP,ok=true;
	char byte;
	pid_t child;
	long result;
	if(pipe(ready))return false;
	if(pipe(stop)){close(ready[0]);close(ready[1]);return false;}
	child=fork();
	if(child==0){
		close(ready[0]);close(stop[1]);
		if(setresgid(1001,kind==MIXED_GIDS?0:1001,1001)||
			setresuid(1001,kind==MIXED_UIDS?0:1001,1001))_exit(120);
		if(prctl(PR_SET_DUMPABLE,kind==NONDUMPABLE||kind==PTRACE_CAP?0:1,
			0UL,0UL,0UL))_exit(121);
		if(write(ready[1],"x",1)!=1)_exit(122);
		close(ready[1]);
		do result=read(stop[0],&byte,1);while(result<0&&errno==EINTR);
		close(stop[0]);
		_exit(result==1&&remote_value==(to_remote&&allowed?0x5678:0x1234)?0:123);
	}
	close(ready[1]);close(stop[0]);
	if(child<0){close(ready[0]);close(stop[1]);return false;}
	do result=read(ready[0],&byte,1);while(result<0&&errno==EINTR);
	close(ready[0]);
	if(result!=1){close(stop[1]);child_ok(child);return false;}
	if(kind==PTRACE_CAP)ok=caps_only(1U<<CAP_SYS_PTRACE);
	else ok=setresgid(1001,1001,1001)==0&&
		setresuid(1001,1001,1001)==0&&caps_only(0);
	if(ok){
		result=syscall(to_remote?SYS_process_vm_writev:SYS_process_vm_readv,
			child,&local,1,&remote,1,0);
		fprintf(stderr,"security-p0: process_vm_%s kind=%u result=%ld expected=%ld\n",
			to_remote?"writev":"readv",(unsigned)kind,result,
			allowed?(long)sizeof(int):-(long)EPERM);
		ok=expect_result("process_vm target",result,allowed?(long)sizeof(int):-EPERM);
		if(ok&&!to_remote&&allowed)ok=local_value==0x1234;
	}
	if(write(stop[1],"x",1)!=1)ok=false;
	close(stop[1]);
	if(!child_ok(child))ok=false;
	if(!ok)return false;
	if(prctl(PR_SET_DUMPABLE,0,0UL,0UL,0UL))return false;
	local_value=0x5678;
	result=syscall(to_remote?SYS_process_vm_writev:SYS_process_vm_readv,
		getpid(),&local,1,&remote,1,0);
	return expect_result("nondumpable self process_vm",result,sizeof(int))&&
		(to_remote?remote_value==0x5678:local_value==0x1234);
}

static bool proc_probe(const char*name,bool self){
	char path[64],byte;
	int fd;
	if(snprintf(path,sizeof(path),"/proc/%d/%s",(int)(self?getpid():getppid()),
		name)>=(int)sizeof(path))return false;
	if(self){
		if(prctl(PR_SET_DUMPABLE,0,0UL,0UL,0UL))return false;
		if(!caps_only(0))return false;
	}else if(setresuid(1002,1002,1002)||!caps_only(0))return false;
	fd=open(path,O_RDONLY);
	if(!self){
		int error=errno;
		if(fd>=0)close(fd);
		return expect_result("protected proc open",fd<0?-error:0,-EACCES);
	}
	if(fd<0)return false;
	ssize_t got=read(fd,&byte,1);
	close(fd);
	return got==1;
}

static bool proc_mem_same_uid(void){
	int fd;
	char path[64];
	if(prctl(PR_SET_DUMPABLE,0,0UL,0UL,0UL))return false;
	fd=open("/proc/self/mem",O_RDONLY);
	if(fd<0)return false;
	if(!caps_only(0)){close(fd);return false;}
	pid_t child=fork();
	if(child==0){
		char byte;
		long result=read(fd,&byte,1);
		int error=errno;
		close(fd);
		if(!expect_result("inherited proc mem read",result<0?-error:0,-EACCES))
			_exit(120);
		snprintf(path,sizeof(path),"/proc/%d/mem",(int)getppid());
		fd=open(path,O_RDONLY);
		error=errno;
		if(fd>=0)close(fd);
		_exit(expect_result("same UID nondumpable proc mem",fd<0?-error:0,
			-EACCES)?0:121);
	}
	close(fd);
	return child_ok(child);
}

static bool ptrace_probe(void){
	if(setresuid(1002,1002,1002)||!caps_only(0))return false;
	return expect_result("ptrace attach pid 1",
		syscall(SYS_ptrace,PTRACE_ATTACH,1,0,0,0,0),-EPERM);
}

void test_security_p0_ptrace(void){
	pid_t child=fork();
	if(child==0)_exit(process_vm_init()?0:120);
	check(child_ok(child),"process_vm_writev cannot write pid 1");
	static const char*names[]={"matching credentials","mixed UIDs","mixed GIDs",
		"nondumpable target","CAP_SYS_PTRACE override"};
	for(unsigned kind=0;kind<=PTRACE_CAP;kind++)for(unsigned write=0;write<2;write++){
		char name[112];
		snprintf(name,sizeof(name),"process_vm_%s checks %s and permits self access",
			write?"writev":"readv",names[kind]);
		child=fork();
		if(child==0)_exit(target_probe(write,kind)?0:120);
		check(child_ok(child),name);
	}
	static const char*nodes[]={"maps","environ","mem"};
	for(unsigned node=0;node<3;node++){
		child=fork();
		if(child==0)_exit(proc_probe(nodes[node],false)?0:120);
		check(child_ok(child),nodes[node]);
	}
	child=fork();
	if(child==0)_exit(proc_probe("maps",true)?0:120);
	check(child_ok(child),"nondumpable self maps remain readable");
	child=fork();
	if(child==0)_exit(proc_probe("regs",true)?0:120);
	check(child_ok(child),"nondumpable self registers remain readable without capabilities");
	child=fork();
	if(child==0)_exit(proc_mem_same_uid()?0:120);
	check(child_ok(child),"proc mem checks nondumpability at open and inherited fd read");
	child=fork();
	if(child==0)_exit(ptrace_probe()?0:120);
	check(child_ok(child),"ptrace attach to pid 1 requires access");
}

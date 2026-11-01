/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stddef.h>
#include<stdio.h>
#include<string.h>
#include<sys/epoll.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<sys/xattr.h>
#include<syscall.h>
#include<unistd.h>

#if defined(__x86_64__)
static_assert(sizeof(struct stat)==144,"native x86 stat size");
static_assert(offsetof(struct stat,st_nlink)==16,"native x86 link count");
static_assert(offsetof(struct stat,st_mode)==24,"native x86 mode");
static_assert(offsetof(struct stat,st_rdev)==40,"native x86 device");
static_assert(sizeof(struct epoll_event)==12,"native x86 epoll size");
static_assert(offsetof(struct epoll_event,data)==4,"native x86 epoll data");

static int clone_tls(void){
	unsigned long base=0;
	int parent_tid=0,child_tid=0,status;
	if(syscall(158,0x1003,(uintptr_t)&base,0,0,0,0)||!base)return 1;
	pid_t child=syscall(56,SIGCHLD|0x00100000|0x01000000|0x00080000,
		0,(uintptr_t)&parent_tid,(uintptr_t)&child_tid,base,0);
	if(!child){
		unsigned long current=0;
		int bad=syscall(158,0x1003,(uintptr_t)&current,0,0,0,0)||
			current!=base||child_tid!=getpid();
		_exit(bad);
	}
	return child<0||waitpid(child,&status,0)!=child||status||parent_tid!=child;
}

static int attributes(int fd,const char*path){
	const char*name="system.posix_acl_access";
	char value[32];
	if(setxattr(path,name,"one",3,~0U)!=-1||errno!=EINVAL||
	   getxattr(path,name,value,sizeof(value))!=-1||errno!=ENODATA||
	   listxattr(path,value,sizeof(value))!=0||
	   removexattr(path,name)!=-1||errno!=ENODATA)return 1;
	if(lsetxattr(path,name,"two",3,~0U)!=-1||errno!=EINVAL||
	   lgetxattr(path,name,value,sizeof(value))!=-1||errno!=ENODATA||
	   llistxattr(path,value,sizeof(value))!=0||
	   lremovexattr(path,name)!=-1||errno!=ENODATA)return 1;
	return fsetxattr(fd,name,"three",5,~0U)!=-1||errno!=EINVAL||
		fgetxattr(fd,name,value,sizeof(value))!=-1||errno!=ENODATA||
		flistxattr(fd,value,sizeof(value))!=0||
		fremovexattr(fd,name)!=-1||errno!=ENODATA;
}
#endif

int coro_native_abi_test(void){
	int failed=0;
#if defined(__x86_64__)
	const char*path="/tmp/coro-native-abi";
	int fd=open(path,O_CREAT|O_RDWR|O_TRUNC,0640);
	struct stat st;
	if(fd<0)return 1;
	failed|=write(fd,"native",6)!=6||fstat(fd,&st)||st.st_size!=6||
		!S_ISREG(st.st_mode)||(st.st_mode&0777)!=0640||st.st_nlink!=1;
	failed|=stat(path,&st)||st.st_size!=6||st.st_nlink!=1;
	if(attributes(fd,path)){
		puts("FAIL: native x86 xattr syscalls");
		failed=1;
	}
	if(clone_tls()){
		puts("FAIL: native x86 clone and arch_prctl");
		failed=1;
	}
	close(fd);unlink(path);
	int pair[2],ep=epoll_create1(EPOLL_CLOEXEC);
	if(ep<0||pipe(pair))return 1;
	struct epoll_event event={.events=EPOLLIN,.data.u64=0x123456789abcdef0ULL};
	struct{struct epoll_event event;unsigned char guard[16];}output;
	memset(&output,0xa5,sizeof(output));
	failed|=epoll_ctl(ep,EPOLL_CTL_ADD,pair[0],&event)||write(pair[1],"x",1)!=1||
		epoll_wait(ep,&output.event,1,1000)!=1||output.event.data.u64!=event.data.u64;
	for(unsigned i=0;i<sizeof(output.guard);i++)if(output.guard[i]!=0xa5)failed=1;
	close(ep);close(pair[0]);close(pair[1]);
#endif
	printf("coro native ABI: %s\n",failed?"FAIL":"PASS");
	return failed;
}

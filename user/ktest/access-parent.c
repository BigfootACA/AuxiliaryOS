/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<sched.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/wait.h>
#include<linux/nsfs.h>
#include"access.h"

extern void ktest_check(bool ok,const char*what);

static int pid_parent_visibility(void){
	if(unshare(CLONE_NEWPID))return 120;
	int fd=open("/proc/self/ns/pid_for_children",O_RDONLY);
	if(fd<0)return 121;
	int parent=ioctl(fd,NS_GET_PARENT);
	close(fd);
	if(parent<0)return 122;
	close(parent);
	pid_t child=fork();
	if(!child){
		fd=open("/proc/self/ns/pid",O_RDONLY);
		if(fd<0||getpid()!=1)_exit(123);
		parent=ioctl(fd,NS_GET_PARENT);
		bool good=parent<0&&errno==EPERM;
		if(parent>=0)close(parent);
		close(fd);
		_exit(good?0:124);
	}
	int status;
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)?
		WEXITSTATUS(status):125;
}

static void test_access_parent(void){
	const char*paths[]={"/proc/self/ns/uts","/proc/self/ns/ipc","/proc/self/ns/mnt"};
	for(unsigned int i=0;i<sizeof(paths)/sizeof(*paths);i++){
		int fd=open(paths[i],O_RDONLY),parent=-1;
		bool good=fd>=0&&(parent=ioctl(fd,NS_GET_PARENT))<0&&errno==EINVAL;
		ktest_check(good,"non-hierarchical namespaces reject NS_GET_PARENT");
		if(parent>=0)close(parent);
		if(fd>=0)close(fd);
	}
	int status;
	pid_t child=fork();
	if(!child)_exit(pid_parent_visibility());
	ktest_check(child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"PID namespace parents must remain inside the caller's visible hierarchy");
}
KTEST_ACCESS(parent_access,"access-parent",test_access_parent);

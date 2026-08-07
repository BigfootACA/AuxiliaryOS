/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Minimal userspace init. It starts either the system shell or the dedicated
 * test program and remains responsible for reaping that child.
 */

#include<errno.h>
#include<stddef.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/wait.h>

extern char**environ;

static int wait_child(pid_t child){
	int status;
	pid_t pid;
	do pid=waitpid(child,&status,0);while(pid<0&&errno==EINTR);
	if(pid<0){
		printf("init: waitpid: %s\n",strerror(errno));
		return 1;
	}
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	return 1;
}

static int run(const char*path,char*const argv[]){
	pid_t child=fork();
	if(child<0){
		printf("init: fork: %s\n",strerror(errno));
		return 1;
	}
	if(child==0){
		execve(path,argv,environ);
		printf("init: exec %s: %s\n",path,strerror(errno));
		exit(127);
	}
	return wait_child(child);
}

int main(int argc,char**argv){
	char*const test_argv[]={"/bin/ktest",NULL};
	char*const stress_argv[]={"/bin/ktest","--fork-stress",NULL};
	char*const network_argv[]={
		"/bin/sh","-c",
		"ip link set dev eth0 up || exit 10; "
		"ip address add 10.0.2.15/24 dev eth0 || exit 11; "
		"ip route show >/dev/null || exit 12; "
		"ip route list dev eth0 >/dev/null || exit 13; "
		"ip route show default >/dev/null || exit 14; "
		"ip route get to 10.0.2.2 >/dev/null || exit 15; "
		"ip route add 198.51.100.0/24 via 10.0.2.2 metric 77 || exit 16; "
		"ip route show 198.51.100.0/24 >/dev/null || exit 17; "
		"ip route del 198.51.100.0/24 via 10.0.2.2 metric 77 || exit 18; "
		"arping -c 4 -w 10 -I eth0 10.0.2.2 || exit 19; "
		"ping -c 4 -W 3 -I eth0 10.0.2.2 || exit 20; "
		"echo 'network command test passed'",
		"network-test",NULL,
	};
	char*const getty_argv[]={"/sbin/getty","115200","console","linux",NULL};
	pid_t self=getpid();
	if(self!=1){
		printf("init: expected pid 1, got %d\n",(int)self);
		return 125;
	}
	if(argc>1&&!strcmp(argv[1],"--test"))return run("/bin/ktest",test_argv);
	if(argc>1&&!strcmp(argv[1],"--fork-stress"))
		return run("/bin/ktest",stress_argv);
	if(argc>1&&!strcmp(argv[1],"--network-test"))
		return run("/bin/sh",network_argv);
	for(;;){
		int status=run("/sbin/getty",getty_argv);
		printf("init: getty exited with %d, restarting\n",status);
		sleep(1);
	}
}

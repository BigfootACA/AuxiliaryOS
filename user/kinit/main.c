/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Minimal userspace init. It starts either the system shell or the dedicated
 * test program and remains responsible for reaping that child.
 */

#include"supervisor.h"
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/wait.h>

extern char**environ;

static int child_status(int status){
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	return 1;
}

static pid_t spawn(const char*path,char*const argv[]){
	pid_t child=fork();
	if(child<0)return -1;
	if(child==0){
		execve(path,argv,environ);
		printf("init: exec %s: %s\n",path,strerror(errno));
		exit(127);
	}
	return child;
}

static int wait_child(pid_t child){
	int status;
	pid_t pid;
	do pid=waitpid(child,&status,0);while(pid<0&&errno==EINTR);
	if(pid<0){
		printf("init: waitpid: %s\n",strerror(errno));
		return 1;
	}
	return child_status(status);
}

static int run(const char*path,char*const argv[]){
	pid_t child=spawn(path,argv);
	if(child<0){
		printf("init: fork: %s\n",strerror(errno));
		return 1;
	}
	return wait_child(child);
}

static bool desktop_available(void){
	struct stat status;
	return stat("/dev/window0",&status)==0&&S_ISCHR(status.st_mode);
}

static pid_t supervisor_spawn(
	void*opaque,const char*path,char*const argv[]
){
	(void)opaque;
	return spawn(path,argv);
}

static pid_t supervisor_wait(
	void*opaque,pid_t pid,int*status,int options
){
	(void)opaque;
	return waitpid(pid,status,options);
}

static int supervisor_now(void*opaque,uint64_t*value){
	struct timespec time;
	(void)opaque;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0)return -1;
	if(time.tv_sec<0||(uint64_t)time.tv_sec>UINT64_MAX/1000){
		errno=EOVERFLOW;
		return -1;
	}
	*value=(uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
	return 0;
}

static const kinit_supervisor_ops supervisor_ops={
	.spawn=supervisor_spawn,
	.wait=supervisor_wait,
	.now_ms=supervisor_now,
};

static void report_supervisor_event(const kinit_supervisor_event*event){
	if(event->flags&KINIT_EVENT_GETTY_EXITED)
		printf("init: getty exited with %d, restarting\n",event->getty_status);
	if(event->flags&KINIT_EVENT_DESKTOP_EXITED)
		printf("init: desktop-session exited with %d, restarting\n",event->desktop_status);
	if(event->flags&KINIT_EVENT_GETTY_START_FAILED)
		printf("init: start getty: %s\n",strerror(event->getty_error));
	if(event->flags&KINIT_EVENT_DESKTOP_START_FAILED)
		printf("init: start desktop-session: %s\n",strerror(event->desktop_error));
	if(event->flags&KINIT_EVENT_WAIT_FAILED)
		printf("init: waitpid: %s\n",strerror(event->wait_error));
}

static void supervise_default(
	char*const getty_argv[],char*const desktop_argv[]
){
	kinit_supervisor supervisor;
	kinit_supervisor_event event;
	if(kinit_supervisor_init(
		&supervisor,&supervisor_ops,NULL,getty_argv,desktop_argv
	)<0){
		printf("init: supervisor: %s\n",strerror(errno));
		return;
	}
	for(;;){
		if(kinit_supervisor_step(
			&supervisor,desktop_available(),&event
		)<0)printf("init: supervisor: %s\n",strerror(errno));
		else report_supervisor_event(&event);
		sleep(1);
	}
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
	char*const desktop_argv[]={"/bin/desktop-session",NULL};
	char*const desktop_pressure_argv[]={
		"/bin/sh","-c",
		"echo 'desktop pressure begin'; "
		"/bin/window-manager --display 0 --mode desktop >/dev/console 2>&1 & "
		"wm_pid=$!; sleep 1; "
		"/bin/desktop-shell --display 0 --mode desktop >/dev/console 2>&1 & "
		"shell_pid=$!; sleep 1; "
		"for round in 1 2 3 4 5 6 7 8; do "
			"echo desktop pressure round $round; "
			"/bin/settings --display 0 --once >/dev/console 2>&1 & p1=$!; "
			"/bin/settings --display 0 --once >/dev/console 2>&1 & p2=$!; "
			"/bin/settings --display 0 --once >/dev/console 2>&1 & p3=$!; "
			"/bin/settings --display 0 --once >/dev/console 2>&1 & p4=$!; "
			"/bin/settings --display 0 --once >/dev/console 2>&1 & p5=$!; "
			"/bin/settings --display 0 --once >/dev/console 2>&1 & p6=$!; "
			"/bin/settings --display 0 --once >/dev/console 2>&1 & p7=$!; "
			"/bin/settings --display 0 --once >/dev/console 2>&1 & p8=$!; "
			"for pid in $p1 $p2 $p3 $p4 $p5 $p6 $p7 $p8; do "
				"wait $pid; status=$?; "
				"if [ $status -ne 0 ]; then "
					"echo desktop pressure settings pid $pid exited $status; "
					"exit 81; "
				"fi; "
			"done; "
		"done; "
		"/bin/kill -0 $wm_pid >/dev/null 2>&1 || exit 82; "
		"/bin/kill -0 $shell_pid >/dev/null 2>&1 || exit 83; "
		"kill $shell_pid $wm_pid >/dev/null 2>&1; "
		"wait $shell_pid >/dev/null 2>&1; wait $wm_pid >/dev/null 2>&1; "
		"echo DESKTOP_PRESSURE_OK",
		"desktop-pressure",NULL,
	};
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
	if(argc>1&&!strcmp(argv[1],"--desktop-pressure"))
		return run("/bin/sh",desktop_pressure_argv);
	supervise_default(getty_argv,desktop_argv);
	return 0;
}

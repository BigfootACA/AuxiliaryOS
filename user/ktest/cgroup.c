/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * cgroup2 at /sys/fs/cgroup: making a group, moving a process into it,
 * its descendants staying in it however they detach, cgroup.events and
 * its POLLPRI, cgroup.kill, rmdir only of an empty group, and only root
 * changing any of it.
 */
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#define CG "/sys/fs/cgroup"
#define GROUP CG "/ktest"

static ssize_t read_file(const char*path,char*buf,size_t len){
	int fd=open(path,O_RDONLY);
	ssize_t n;
	if(fd<0)return -1;
	n=read(fd,buf,len-1);
	close(fd);
	if(n>=0)buf[n]=0;
	return n;
}

static int write_file(const char*path,const char*text){
	int fd=open(path,O_WRONLY);
	ssize_t n;
	if(fd<0)return -1;
	n=write(fd,text,strlen(text));
	close(fd);
	return n==(ssize_t)strlen(text)?0:-1;
}

static int count_lines(const char*text){
	int n=0;
	for(;*text;text++)n+=*text=='\n';
	return n;
}

static void sleep_ms(unsigned ms){
	struct timespec ts={.tv_sec=ms/1000,.tv_nsec=(int64_t)(ms%1000)*1000000};
	while(nanosleep(&ts,&ts)<0&&errno==EINTR);
}

// a child that joins the group, and leaves three processes running in it, one detached by setsid
static int join_and_spread(int ready){
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	if(!fork()){
		setsid();
		if(!fork())for(;;)pause();
		for(;;)pause();
	}
	(void)write(ready,"r",1);
	for(;;)pause();
}

static int stranger(void){
	if(setuid(1000))return 1;
	if(mkdir(CG "/nope",0755)>=0||errno!=EACCES)return 2;
	if(write_file(GROUP "/cgroup.procs","0")>=0||errno!=EACCES)return 3;
	if(write_file(GROUP "/cgroup.signal","15")>=0||errno!=EACCES)return 4;
	return 0;
}

void test_cgroup(void){
	char buf[512];
	struct pollfd p;
	int fds[2],status,events;
	pid_t child,stray;
	char c;
	printf("ktest: cgroup\n");
	// the root group under a bare init, its unit's group under esysmgr
	check(read_file("/proc/self/cgroup",buf,sizeof(buf))>4&&!strncmp(buf,"0::/",4)&&buf[strlen(buf)-1]=='\n',
		"a process starts in one cgroup2 group");
	check(read_file(CG "/cgroup.controllers",buf,sizeof(buf))==0&&read_file(CG "/cgroup.type",buf,sizeof(buf))>0,"cgroup2 is mounted");
	rmdir(GROUP);
	check(mkdir(GROUP,0755)==0&&read_file(GROUP "/cgroup.procs",buf,sizeof(buf))==0,"a new group is empty");
	check(read_file(GROUP "/cgroup.events",buf,sizeof(buf))>0&&strstr(buf,"populated 0"),"and not populated");
	events=open(GROUP "/cgroup.events",O_RDONLY);
	if(pipe(fds))return;
	child=fork();
	if(!child)_exit(join_and_spread(fds[1]));
	check(read(fds[0],&c,1)==1,"a child joins it and spreads");
	// the setsid child's own child may still be on its way into the world
	for(int i=0;i<100&&read_file(GROUP "/cgroup.procs",buf,sizeof(buf))>0&&count_lines(buf)<3;i++)sleep_ms(10);
	check(count_lines(buf)==3,"all three of its processes are in it, the detached ones too");
	snprintf(buf,sizeof(buf),"/proc/%d/cgroup",(int)child);
	{
		char text[64];
		check(read_file(buf,text,sizeof(text))>0&&!strcmp(text,"0::/ktest\n"),"and /proc says so");
	}
	p=(struct pollfd){.fd=events,.events=POLLPRI};
	check(poll(&p,1,1000)==1&&(p.revents&POLLPRI),"a change of populated wakes a poller");
	check(read_file(GROUP "/cgroup.events",buf,sizeof(buf))>0&&strstr(buf,"populated 1"),"which now says populated");
	(void)read(events,buf,sizeof(buf));
	lseek(events,0,SEEK_SET);
	check(rmdir(GROUP)<0&&errno==EBUSY,"a populated group cannot be removed");
	check(mkdir(GROUP "/sub",0755)==0&&rmdir(GROUP "/sub")==0,"one below is made and removed");
	{
		int r;
		pid_t pid=fork();
		if(!pid)_exit(stranger());
		r=waitpid(pid,&status,0)==pid&&WIFEXITED(status)?WEXITSTATUS(status):-1;
		if(r)printf("  stranger failed at %d\n",r);
		check(!r,"only root makes groups and moves processes");
	}
	check(write_file(GROUP "/cgroup.signal","0")<0&&errno==EINVAL,"cgroup.signal rejects invalid signals");
	check(write_file(GROUP "/cgroup.signal","19")==0&&waitpid(child,&status,WUNTRACED)==child&&
		WIFSTOPPED(status)&&WSTOPSIG(status)==SIGSTOP,"cgroup.signal stops members across process groups");
	check(write_file(GROUP "/cgroup.signal","18")==0,"cgroup.signal continues members");
	check(write_file(GROUP "/cgroup.kill","1")==0,"cgroup.kill");
	p=(struct pollfd){.fd=events,.events=POLLPRI};
	check(poll(&p,1,2000)==1&&(p.revents&POLLPRI),"ends everything in it, which the poller hears of");
	check(waitpid(child,&status,0)==child&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL,"the child among them");
	// the orphans went to init, which reaps them
	for(int i=0;i<100&&read_file(GROUP "/cgroup.procs",buf,sizeof(buf))!=0;i++)sleep_ms(10);
	check(read_file(GROUP "/cgroup.procs",buf,sizeof(buf))==0&&read_file(GROUP "/cgroup.events",buf,sizeof(buf))>0&&
		strstr(buf,"populated 0"),"and it is empty again");
	close(events);
	stray=fork();
	if(!stray){
		write_file(GROUP "/cgroup.procs","0");
		_exit(0);
	}
	waitpid(stray,&status,0);
	check(rmdir(GROUP)==0&&access(GROUP,F_OK)<0,"an empty group is removed, even with a process that ended in it");
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

typedef struct snapshot_header{int error;uint32_t length;}snapshot_header;
static pid_t workers[4];

static uint64_t clock_ms(void){
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0)return 0;
	return (uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
}

void pkgd_snapshot_reap(bool stop){
	for(size_t i=0;i<sizeof(workers)/sizeof(workers[0]);i++)if(workers[i]){
		if(stop)(void)kill(workers[i],SIGKILL);
		pid_t result=waitpid(workers[i],NULL,WNOHANG);
		if(result==workers[i]||(result<0&&errno==ECHILD))workers[i]=0;
	}
}

static int send_all(int fd,const void*data,size_t length){
	size_t used=0;
	while(used<length){
		ssize_t got=write(fd,(const char*)data+used,length-used);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)return -1;
		used+=(size_t)got;
	}
	return 0;
}

int pkgd_snapshot_child(int fd,int output){
	struct stat st;snapshot_header header={0};char buffer[4096];
	if(fstat(fd,&st)<0)header.error=errno;
	else if(!S_ISREG(st.st_mode)||st.st_size<22||(uint64_t)st.st_size>PKGD_ARCHIVE_MAX)
		header.error=EINVAL;
	else header.length=(uint32_t)st.st_size;
	if(send_all(output,&header,sizeof(header))<0||header.error)return 1;
	for(size_t used=0;used<header.length;){
		size_t left=header.length-used;if(left>sizeof(buffer))left=sizeof(buffer);
		ssize_t got=pread(fd,buffer,left,(off_t)used);
		if(got<0&&errno==EINTR)continue;
		if(got<=0||send_all(output,buffer,(size_t)got)<0)return 1;
		used+=(size_t)got;
	}
	return 0;
}

static int receive(int fd,void*data,size_t length,uint64_t deadline,bool(*alive)(void)){
	size_t used=0;
	while(used<length){
		uint64_t now=clock_ms();
		if(!now||now>=deadline){errno=ETIMEDOUT;return -1;}
		if(alive&&!alive())return -1;
		struct pollfd item={.fd=fd,.events=POLLIN};
		int wait=deadline-now>50?50:(int)(deadline-now),result=poll(&item,1,wait);
		if(result<0&&errno==EINTR)continue;
		if(result<0)return -1;
		if(!result)continue;
		ssize_t got=read(fd,(char*)data+used,length-used);
		if(got<0&&errno==EINTR)continue;
		if(got<=0){errno=EIO;return -1;}
		used+=(size_t)got;
	}
	return 0;
}

int pkgd_snapshot(int fd,void**data,size_t*length,unsigned timeout,bool(*alive)(void)){
	int pipefd[2],slot=-1,result=-1,saved;pid_t child;void*buffer=NULL;snapshot_header header;
	pkgd_snapshot_reap(false);
	for(size_t i=0;i<sizeof(workers)/sizeof(workers[0]);i++)if(!workers[i]){slot=(int)i;break;}
	if(slot<0){errno=EBUSY;return -1;}
	uint64_t now=clock_ms(),deadline=now+timeout;
	if(!now||!timeout){errno=EINVAL;return -1;}
	if(pipe2(pipefd,O_CLOEXEC)<0)return -1;
	child=fork();
	if(!child){
		char input[24],output[24];sigset_t inherited;
		close(pipefd[0]);
		/* The service blocks it for itself, not for what it starts. */
		sigemptyset(&inherited);
		sigaddset(&inherited,SIGCHLD);
		if(sigprocmask(SIG_UNBLOCK,&inherited,NULL)<0)_exit(127);
		if(fcntl(fd,F_SETFD,0)<0||fcntl(pipefd[1],F_SETFD,0)<0)_exit(127);
		snprintf(input,sizeof(input),"%d",fd);snprintf(output,sizeof(output),"%d",pipefd[1]);
		char*args[]={"/bin/pkgd","snapshot",input,output,NULL};
		execv(args[0],args);_exit(127);
	}
	close(pipefd[1]);
	if(child<0){saved=errno;close(pipefd[0]);errno=saved;return -1;}
	workers[slot]=child;
	if(receive(pipefd[0],&header,sizeof(header),deadline,alive)<0)goto done;
	if(header.error){errno=header.error;goto done;}
	if(header.length<22||header.length>PKGD_ARCHIVE_MAX){errno=EFBIG;goto done;}
	if(!(buffer=malloc(header.length)))goto done;
	if(receive(pipefd[0],buffer,header.length,deadline,alive)<0)goto done;
	*data=buffer;*length=header.length;buffer=NULL;result=0;
done:
	saved=errno;close(pipefd[0]);free(buffer);
	if(result<0)(void)kill(child,SIGKILL);
	pkgd_snapshot_reap(false);errno=saved;return result;
}

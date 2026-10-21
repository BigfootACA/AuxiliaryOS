/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Each unit that starts processes has a control group of its own under
 * /sys/fs/cgroup/esysmgr, which its processes join before they exec and
 * cannot leave, so whatever they start is found again however it
 * detached. cgroup.events tells, through the loop, when nothing is left.
 */
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/epoll.h>
#include<sys/stat.h>
#include"esysmgr.h"

// a group's path and the name of a file in it, a unit's name being 255 at most
#define CGROUP_PATH_MAX 512

struct cgroup_watch{
	char path[CGROUP_PATH_MAX];
	int events;
	watch*w;
	bool populated;
	cgroup_empty_fn empty;
	void*ctx;
};

// what cgroup.events says now
static bool read_populated(cgroup_watch*cg){
	char buf[64];
	ssize_t n;
	if(lseek(cg->events,0,SEEK_SET)<0||(n=read(cg->events,buf,sizeof(buf)-1))<0)return cg->populated;
	buf[n]=0;
	return strstr(buf,"populated 1")!=NULL;
}

static void on_events(void*ctx,uint32_t ev){
	cgroup_watch*cg=ctx;
	bool was=cg->populated;
	(void)ev;
	cg->populated=read_populated(cg);
	if(was&&!cg->populated&&cg->empty)cg->empty(cg->ctx);
}

cgroup_watch*cgroup_open(const char*name,cgroup_empty_fn empty,void*ctx){
	cgroup_watch*cg=calloc(1,sizeof(*cg));
	char events[CGROUP_PATH_MAX+32];
	int r;
	if(!cg)return NULL;
	if((size_t)snprintf(cg->path,sizeof(cg->path),ESYSMGR_CGROUP "/%s",name)>=sizeof(cg->path))r=ENAMETOOLONG;
	else r=mkdir_p(cg->path,0755);
	if(r){
		mgr_log(LOG_WARN,"%s: no control group: %s",name,strerror(r));
		free(cg);
		return NULL;
	}
	snprintf(events,sizeof(events),"%s/cgroup.events",cg->path);
	if((cg->events=open(events,O_RDONLY|O_CLOEXEC))<0){
		free(cg);
		return NULL;
	}
	cg->empty=empty;
	cg->ctx=ctx;
	cg->populated=read_populated(cg);
	cg->w=watch_fd(cg->events,EPOLLPRI|EPOLLERR,on_events,cg);
	return cg;
}

void cgroup_close(cgroup_watch*cg){
	if(!cg)return;
	unwatch(cg->w);
	close(cg->events);
	// a group something is still in stays, and is used again next time
	(void)rmdir(cg->path);
	free(cg);
}

const char*cgroup_path(const cgroup_watch*cg){
	return cg?cg->path:NULL;
}

bool cgroup_populated(cgroup_watch*cg){
	if(!cg)return false;
	cg->populated=read_populated(cg);
	return cg->populated;
}

size_t cgroup_pids(cgroup_watch*cg,pid_t*out,size_t cap){
	char path[CGROUP_PATH_MAX+32],*text,*at,*end;
	size_t n=0;
	if(!cg)return 0;
	snprintf(path,sizeof(path),"%s/cgroup.procs",cg->path);
	if(!(text=read_text(path,NULL)))return 0;
	for(at=text;*at&&n<cap;at=end){
		long pid=strtol(at,&end,10);
		if(end==at)break;
		if(pid>0)out[n++]=(pid_t)pid;
		while(*end=='\n')end++;
	}
	free(text);
	return n;
}

int cgroup_signal(cgroup_watch*cg,int sig){
	char path[CGROUP_PATH_MAX+32],*text,*at,*end;
	size_t n=0;
	if(!cg)return ESRCH;
	snprintf(path,sizeof(path),"%s/cgroup.procs",cg->path);
	if(!(text=read_text(path,NULL)))return errno;
	// every one of them, however many
	for(at=text;*at;at=end){
		long pid=strtol(at,&end,10);
		if(end==at)break;
		if(pid>0){
			(void)kill((pid_t)pid,sig);
			// a stopped process wakes to take a terminating signal
			if(sig!=SIGKILL&&sig!=SIGCONT)(void)kill((pid_t)pid,SIGCONT);
			n++;
		}
		while(*end=='\n')end++;
	}
	free(text);
	return n?0:ESRCH;
}

int cgroup_kill_all(cgroup_watch*cg){
	char path[CGROUP_PATH_MAX+32];
	if(!cg)return ESRCH;
	snprintf(path,sizeof(path),"%s/cgroup.kill",cg->path);
	return write_text(path,"1");
}

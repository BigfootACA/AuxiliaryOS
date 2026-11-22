/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Each unit that starts processes has a control group of its own under
 * /sys/fs/cgroup/system, which its processes join before they exec and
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
#define CGROUP_PRUNE_DEPTH_MAX 64U

/*
 * cgroup.events twice over: a read takes what it says as seen by the
 * handle it is read through, so a change looked at through the one the
 * loop waits on would never wake it. Asking what it says now goes through
 * a handle of its own, opened for the asking and closed after it.
 */
struct cgroup_watch{
	char path[CGROUP_PATH_MAX];
	int events;
	watch*w;
	bool populated;
	cgroup_empty_fn empty;
	void*ctx;
};

// what cgroup.events says now, read through fd
static bool read_populated(cgroup_watch*cg,int fd){
	char buf[64];
	ssize_t n;
	if(lseek(fd,0,SEEK_SET)<0||(n=read(fd,buf,sizeof(buf)-1))<0)return cg->populated;
	buf[n]=0;
	return strstr(buf,"populated 1")!=NULL;
}

static void on_events(void*ctx,uint32_t ev){
	cgroup_watch*cg=ctx;
	bool was=cg->populated;
	(void)ev;
	cg->populated=read_populated(cg,cg->events);
	if(was&&!cg->populated&&cg->empty)cg->empty(cg->ctx);
}

cgroup_watch*cgroup_open(const char*name,int*error,cgroup_empty_fn empty,void*ctx){
	cgroup_watch*cg=calloc(1,sizeof(*cg));
	char events[CGROUP_PATH_MAX+32];
	int r=0;
	if(error)*error=0;
	if(!cg)r=ENOMEM;
	else if((size_t)snprintf(cg->path,sizeof(cg->path),ESYSMGR_CGROUP "/%s",name)>=sizeof(cg->path))r=ENAMETOOLONG;
	else r=mkdir_p(cg->path,0755);
	if(r){
		if(error)*error=r;
		errno=r;
		mgr_log(LOG_WARN,"%s: no control group: %s",name,strerror(r));
		free(cg);
		return NULL;
	}
	snprintf(events,sizeof(events),"%s/cgroup.events",cg->path);
	if((cg->events=open(events,O_RDONLY|O_CLOEXEC))<0){
		r=errno;
		if(error)*error=r;
		free(cg);
		return NULL;
	}
	cg->empty=empty;
	cg->ctx=ctx;
	cg->populated=read_populated(cg,cg->events);
	cg->w=watch_fd(cg->events,EPOLLPRI|EPOLLERR,on_events,cg);
	if(!cg->w){
		r=errno?:ENOMEM;
		if(error)*error=r;
		cgroup_close(cg);
		errno=r;
		return NULL;
	}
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

/*
 * What cgroup.events says now, leaving alone what on_events last saw and
 * what the loop waits on: had a look in between taken the change from
 * populated to empty for its own, on_events would never see it, and nobody
 * would hear the group is empty.
 */
bool cgroup_populated(cgroup_watch*cg){
	char events[CGROUP_PATH_MAX+32];
	int fd;
	bool populated;
	if(!cg)return false;
	snprintf(events,sizeof(events),"%s/cgroup.events",cg->path);
	if((fd=open(events,O_RDONLY|O_CLOEXEC))<0)return cg->populated;
	populated=read_populated(cg,fd);
	close(fd);
	return populated;
}

int cgroup_join(cgroup_watch*cg,pid_t pid){
	char path[CGROUP_PATH_MAX+32],text[32];
	int error;
	if(!cg)return ESRCH;
	if(pid<0)return EINVAL;
	snprintf(path,sizeof(path),"%s/cgroup.procs",cg->path);
	snprintf(text,sizeof(text),"%d",(int)pid);
	error=write_text(path,text);
	if(!error)cg->populated=true;
	return error;
}

void cgroup_note_populated(cgroup_watch*cg){
	if(cg)cg->populated=true;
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

int cgroup_kill_all(cgroup_watch*cg){
	char path[CGROUP_PATH_MAX+32];
	if(!cg)return ESRCH;
	snprintf(path,sizeof(path),"%s/cgroup.kill",cg->path);
	return write_text(path,"1");
}

int cgroup_signal(cgroup_watch*cg,int sig){
	char path[CGROUP_PATH_MAX+32],text[16];
	if(!cg)return ESRCH;
	if(sig<=0||sig>64)return EINVAL;
	snprintf(path,sizeof(path),"%s/cgroup.signal",cg->path);
	snprintf(text,sizeof(text),"%d",sig);
	return write_text(path,text);
}

static int remove_empty_children(const char*path,unsigned depth){
	char child[CGROUP_PATH_MAX+256];
	char**names;
	int result=0;
	if(depth>=CGROUP_PRUNE_DEPTH_MAX)return ELOOP;
	if(!(names=list_dir(path)))return errno==ENOENT?0:errno;
	for(char**name=names;*name;name++){
		int fd,r;
		if(snprintf(child,sizeof(child),"%s/%s",path,*name)>=(int)sizeof(child)){
			result=ENAMETOOLONG;
			continue;
		}
		fd=open(child,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
		if(fd<0){
			if(errno==ENOTDIR||errno==ENOENT)continue;
			if(!result)result=errno;
			continue;
		}
		close(fd);
		r=remove_empty_children(child,depth+1);
		if(r&&r!=EBUSY){
			if(!result)result=r;
			continue;
		}
		if(r==EBUSY){
			result=EBUSY;
			continue;
		}
		if(rmdir(child)<0&&errno!=ENOENT){
			if(errno==EBUSY)result=EBUSY;
			else if(!result)result=errno;
		}
	}
	strv_free(names);
	return result;
}

int cgroup_remove_empty_children(cgroup_watch*cg){
	if(!cg)return ESRCH;
	return remove_empty_children(cg->path,0);
}

int cgroup_remove(cgroup_watch*cg){
	if(!cg)return ESRCH;
	return rmdir(cg->path)?errno:0;
}

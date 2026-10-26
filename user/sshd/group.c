/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>

static int control(sshgroup*g,const char*name,unsigned value){
	char path[800],text[32];
	if(!g->path[0])return -1;
	snprintf(path,sizeof(path),"%s/%s",g->path,name);
	int fd=open(path,O_WRONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return -1;
	int n=snprintf(text,sizeof(text),"%u",value);
	int r=ssh_io(fd,text,n,true);close(fd);return r;
}

int ssh_group_create(sshgroup*g){
	static unsigned serial;
	char path[512];
	FILE*f=fopen("/proc/self/cgroup","r");
	if(!f)return -1;
	bool ok=fgets(path,sizeof(path),f)&&!strncmp(path,"0::/",4)&&strchr(path,'\n');
	fclose(f);
	if(!ok)return -1;
	*strchr(path,'\n')=0;
	if(snprintf(g->path,sizeof(g->path),"/sys/fs/cgroup%s/ssh-%d-%u",
		strcmp(path+3,"/")?path+3:"",getpid(),++serial)>=(int)sizeof(g->path))return -1;
	if(mkdir(g->path,0700)<0){g->path[0]=0;return -1;}
	return 0;
}

int ssh_group_join(sshgroup*g){return control(g,"cgroup.procs",0);}

int ssh_group_signal(sshgroup*g,int sig){
	return control(g,sig==SIGKILL?"cgroup.kill":"cgroup.signal",sig==SIGKILL?1:sig);
}

void ssh_group_stop(sshgroup*g){
	if(!g->path[0])return;
	ssh_group_signal(g,SIGHUP);ssh_group_signal(g,SIGCONT);
	struct timespec pause={.tv_nsec=100000000};
	while(nanosleep(&pause,&pause)<0&&errno==EINTR);
	ssh_group_signal(g,SIGKILL);
}

void ssh_group_free(sshgroup*g){
	for(unsigned i=0;g->path[0]&&i<50;i++){
		if(rmdir(g->path)==0||errno==ENOENT){g->path[0]=0;break;}
		if(errno!=EBUSY)break;
		struct timespec pause={.tv_nsec=10000000};nanosleep(&pause,NULL);
	}
}

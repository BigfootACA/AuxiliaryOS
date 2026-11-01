/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Interactive process groups and job table. */
#include"sh.h"

#define SH_MAX_JOBS 32

typedef struct job{
	int id;
	pid_t pgid;
	pid_t last_pid;
	pid_t*children;
	size_t count;
	int status;
	int stop_status;
	char*command;
	bool stopped;
}job;

static job jobs[SH_MAX_JOBS];
static size_t job_count;
static int next_job=1;

size_t sh_job_count(void){
	return job_count;
}

static int status_code(int status){
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	if(WIFSTOPPED(status))return 128+WSTOPSIG(status);
	return 1;
}

static void remove_job(size_t index){
	free(jobs[index].command);
	free(jobs[index].children);
	jobs[index]=jobs[--job_count];
}

static job*find_job(const char*argument){
	int id=0;
	int i;
	if(argument){
		if(argument[0]=='%')argument++;
		id=atoi(argument);
	}
	for(i=(int)job_count-1;i>=0;i--)
		if(!id||jobs[i].id==id)return &jobs[i];
	return NULL;
}

static bool has_children(job*entry){
	for(size_t index=0;index<entry->count;index++)
		if(entry->children[index]>0)return true;
	return false;
}

static bool wait_group(job*entry,int options){
	int current;
	pid_t pid;
	while(has_children(entry)){
		pid=waitpid(-entry->pgid,&current,options);
		if(pid<0){
			if(errno==EINTR)continue;
			if(errno!=ECHILD)entry->status=1;
			return false;
		}
		if(!pid)return true;
		for(size_t index=0;index<entry->count;index++){
			if(entry->children[index]!=pid)continue;
			if(WIFSTOPPED(current)){
				entry->stopped=true;
				entry->stop_status=status_code(current);
				return true;
			}
			if(pid==entry->last_pid)entry->status=status_code(current);
			entry->children[index]=0;
			break;
		}
	}
	return false;
}

static bool wait_children(job*entry,int options){
	bool live=false;

	for(size_t index=0;index<entry->count;index++){
		pid_t child=entry->children[index],waited;
		int status;

		if(child<=0)continue;
		do waited=waitpid(child,&status,options);while(waited<0&&errno==EINTR);
		if(waited>0&&!WIFSTOPPED(status)){
			if(waited==entry->last_pid)entry->status=status_code(status);
			entry->children[index]=0;
		}else if(waited<0&&errno==ECHILD)entry->children[index]=0;
		else{
			live=true;
			if(waited>0&&WIFSTOPPED(status)){
				entry->stopped=true;
				entry->stop_status=status_code(status);
			}
		}
	}
	return live;
}

void sh_reap_jobs(void){
	size_t i=0;
	while(i<job_count){
		bool live=jobs[i].pgid?
			wait_group(&jobs[i],WNOHANG|WUNTRACED):
			wait_children(&jobs[i],WNOHANG|WUNTRACED);
		if(!live){
			if(sh_interactive)sh_fdprintf(
				1,"[%d] Done\t%s\n",jobs[i].id,jobs[i].command
			);
			remove_job(i);
			continue;
		}
		i++;
	}
}

static void add_job(const job*source,const char*command){
	job*entry;
	pid_t*members=NULL;
	if(job_count>=SH_ARRAY_SIZE(jobs))return;
	if(source->count){
		if(!(members=malloc(source->count*sizeof(*members))))return;
		memcpy(members,source->children,source->count*sizeof(*members));
	}
	entry=&jobs[job_count++];
	*entry=*source;
	entry->id=next_job++;
	entry->command=strdup(command?:"command");
	entry->children=members;
	if(sh_interactive)sh_fdprintf(1,"[%d] %lld\n",entry->id,(long long)entry->pgid);
}

void sh_add_job(
	pid_t pgid,pid_t last_pid,const char*command,
	const pid_t*children,size_t count
){
	job entry={.pgid=pgid,.last_pid=last_pid,
		.children=(pid_t*)children,.count=count};
	add_job(&entry,command);
}

static int foreground_job(job*entry){
	if(sh_interactive)tcsetpgrp(0,entry->pgid);
	wait_group(entry,WUNTRACED);
	if(sh_interactive){
		tcsetpgrp(0,sh_pgid);
		tcsetattr(0,TCSANOW,&sh_termios);
	}
	return entry->stopped?entry->stop_status:entry->status;
}

int sh_wait_foreground(
	pid_t pgid,pid_t last_pid,const char*command,pid_t*children,size_t count
){
	job entry={.pgid=pgid,.last_pid=last_pid,.children=children,.count=count};
	int status=foreground_job(&entry);

	if(entry.stopped)add_job(&entry,command);
	return status;
}

int sh_wait_one(pid_t pid){
	int status;
	pid_t result;
	do result=waitpid(pid,&status,0);while(result<0&&errno==EINTR);
	if(result<0)return 1;
	return status_code(status);
}

void sh_child_signals(void){
	signal(SIGINT,SIG_DFL);
	signal(SIGQUIT,SIG_DFL);
	signal(SIGTSTP,SIG_DFL);
	signal(SIGTTIN,SIG_DFL);
	signal(SIGTTOU,SIG_DFL);
	signal(SIGCHLD,SIG_DFL);
}

static int builtin_jobs(void){
	size_t i;
	sh_reap_jobs();
	for(i=0;i<job_count;i++)sh_fdprintf(
		1,"[%d] %s\t%s\n",jobs[i].id,
		jobs[i].stopped?"Stopped":"Running",jobs[i].command
	);
	return 0;
}

static int builtin_fg_bg(int argc,char**argv,bool foreground){
	job*entry;
	int status;
	if(!sh_interactive){
		sh_fdprintf(2,"sh: %s: no job control\n",argv[0]);
		return 1;
	}
	entry=find_job(argc>1?argv[1]:NULL);
	if(!entry){
		sh_fdprintf(2,"sh: no such job\n");
		return 1;
	}
	if(kill(-entry->pgid,SIGCONT)<0)return 1;
	entry->stopped=false;
	if(!foreground)return 0;
	status=foreground_job(entry);
	if(!entry->stopped)remove_job((size_t)(entry-jobs));
	return status;
}

static int wait_job(job*entry){
	bool stopped;
	size_t index=(size_t)(entry-jobs);
	int status;

	bool live=entry->pgid?wait_group(entry,WUNTRACED):
		wait_children(entry,WUNTRACED);
	stopped=live&&entry->stopped;
	status=stopped?entry->stop_status:entry->status;
	if(!stopped)remove_job(index);
	return status;
}

static int builtin_wait(int argc,char**argv){
	int status=0;
	int wait_status;
	pid_t pid,result;
	job*entry;
	if(argc>1&&argv[1][0]=='%'){
		entry=find_job(argv[1]);
		return entry?wait_job(entry):127;
	}
	if(argc==1){
		while(job_count){
			status=wait_job(&jobs[job_count-1]);
			if(job_count&&jobs[job_count-1].stopped)return status;
		}
		return status;
	}
	pid=(pid_t)atoll(argv[1]);
	for(size_t index=0;index<job_count;index++)
		if(jobs[index].last_pid==pid)return wait_job(&jobs[index]);
	do result=waitpid(pid,&wait_status,0);while(result<0&&errno==EINTR);
	return result<0?127:status_code(wait_status);
}

bool sh_job_builtin_name(const char*name){
	return !strcmp(name,"jobs")||!strcmp(name,"fg")||
		!strcmp(name,"bg")||!strcmp(name,"wait");
}

int sh_job_builtin(int argc,char**argv){
	if(!strcmp(argv[0],"jobs"))return builtin_jobs();
	if(!strcmp(argv[0],"fg"))return builtin_fg_bg(argc,argv,true);
	if(!strcmp(argv[0],"bg"))return builtin_fg_bg(argc,argv,false);
	if(!strcmp(argv[0],"wait"))return builtin_wait(argc,argv);
	return 1;
}

void sh_init_job_control(void){
	if(!sh_interactive)return;
	sh_pid=getpid();
	if(setsid()<0&&errno!=EPERM)setpgid(0,0);
	sh_pgid=getpgrp();
	ioctl(0,TIOCSCTTY,0);
	tcsetpgrp(0,sh_pgid);
	tcgetattr(0,&sh_termios);
	signal(SIGINT,SIG_IGN);
	signal(SIGQUIT,SIG_IGN);
	signal(SIGTSTP,SIG_IGN);
	signal(SIGTTIN,SIG_IGN);
	signal(SIGTTOU,SIG_IGN);
}

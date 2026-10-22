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

static int wait_group(pid_t pgid,pid_t last_pid,bool*stopped){
	int status=0;
	int current;
	pid_t pid;
	*stopped=false;
	for(;;){
		pid=waitpid(-pgid,&current,WUNTRACED);
		if(pid<0){
			if(errno==EINTR)continue;
			if(errno==ECHILD)break;
			return 1;
		}
		if(WIFSTOPPED(current)){
			*stopped=true;
			return status_code(current);
		}
		if(pid==last_pid)status=status_code(current);
	}
	return status;
}

void sh_reap_jobs(void){
	size_t i=0;
	while(i<job_count){
		int status;
		pid_t pid;
		bool live=false;
		bool stopped=false;
		for(;;){
			pid=waitpid(-jobs[i].pgid,&status,WNOHANG|WUNTRACED);
			if(pid<=0)break;
			if(WIFSTOPPED(status))stopped=true;
		}
		if(pid==0||errno==EINTR)live=true;
		if(stopped)jobs[i].stopped=true;
		if(!live&&pid<0&&errno==ECHILD){
			sh_fdprintf(1,"[%d] Done\t%s\n",jobs[i].id,jobs[i].command);
			remove_job(i);
			continue;
		}
		i++;
	}
}

void sh_add_job(
	pid_t pgid,pid_t last_pid,const char*command,bool stopped
){
	job*entry;
	if(job_count>=SH_ARRAY_SIZE(jobs))return;
	entry=&jobs[job_count++];
	entry->id=next_job++;
	entry->pgid=pgid;
	entry->last_pid=last_pid;
	entry->command=strdup(command?:"command");
	entry->stopped=stopped;
	sh_fdprintf(1,"[%d] %lld\n",entry->id,(long long)pgid);
}

int sh_wait_foreground(
	pid_t pgid,pid_t last_pid,const char*command
){
	bool stopped;
	int status;
	if(sh_interactive)tcsetpgrp(0,pgid);
	status=wait_group(pgid,last_pid,&stopped);
	if(sh_interactive){
		tcsetpgrp(0,sh_pgid);
		tcsetattr(0,TCSANOW,&sh_termios);
	}
	if(stopped)sh_add_job(pgid,last_pid,command,true);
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
	job*entry=find_job(argc>1?argv[1]:NULL);
	pid_t pgid,last_pid;
	size_t index;
	char*command;
	int status;
	if(!entry){
		sh_fdprintf(2,"sh: no such job\n");
		return 1;
	}
	if(kill(-entry->pgid,SIGCONT)<0)return 1;
	entry->stopped=false;
	if(!foreground)return 0;
	pgid=entry->pgid;
	last_pid=entry->last_pid;
	command=strdup(entry->command);
	index=(size_t)(entry-jobs);
	remove_job(index);
	status=sh_wait_foreground(pgid,last_pid,command);
	free(command);
	return status;
}

static int wait_job(job*entry){
	bool stopped;
	size_t index=(size_t)(entry-jobs);
	int status=wait_group(entry->pgid,entry->last_pid,&stopped);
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

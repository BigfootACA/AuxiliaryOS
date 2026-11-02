/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Interactive process groups and job table. */
#include"sh.h"
#include<limits.h>

#define SH_MAX_JOBS 32

typedef enum job_state{
	JOB_RUNNING,
	JOB_STOPPED,
	JOB_DONE,
	JOB_ERROR,
}job_state;

typedef struct job_member{
	pid_t pid;
	job_state state;
	int status;
}job_member;

typedef struct job{
	int id;
	pid_t pgid;
	pid_t last_pid;
	job_member*members;
	size_t count;
	int status;
	char*command;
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
	free(jobs[index].members);
	jobs[index]=jobs[--job_count];
}

static job*find_job(const char*argument){
	long id=0;
	char*end;
	job*entry=NULL;
	int i;
	if(argument){
		if(argument[0]=='%')argument++;
		errno=0;
		id=strtol(argument,&end,10);
		if(errno||end==argument||*end||id<=0||id>INT_MAX)return NULL;
	}
	for(i=(int)job_count-1;i>=0;i--){
		if(id&&jobs[i].id==id)return &jobs[i];
		if(!id&&jobs[i].id>0&&(!entry||jobs[i].id>entry->id))entry=&jobs[i];
	}
	return entry;
}

static job_state member_state(const job*entry){
	bool live=false;

	for(size_t index=0;index<entry->count;index++){
		if(entry->members[index].state==JOB_RUNNING)return JOB_RUNNING;
		if(entry->members[index].state==JOB_STOPPED)live=true;
	}
	return live?JOB_STOPPED:JOB_DONE;
}

static int job_status(const job*entry){
	if(member_state(entry)==JOB_STOPPED)
		for(size_t index=entry->count;index>0;index--)
			if(entry->members[index-1].state==JOB_STOPPED)
				return status_code(entry->members[index-1].status);
	return entry->status;
}

static job_state poll_job(job*entry){
	for(size_t index=0;index<entry->count;index++){
		job_member*member=&entry->members[index];

		while(member->state!=JOB_DONE){
			pid_t waited;
			int status;
			do waited=waitpid(member->pid,&status,
				WNOHANG|WUNTRACED|WCONTINUED);
			while(waited<0&&errno==EINTR);
			if(!waited)break;
			if(waited<0){
				if(errno!=ECHILD)return JOB_ERROR;
				if(member->pid==entry->last_pid)entry->status=127;
				member->state=JOB_DONE;
				member->pid=0;
				break;
			}
			member->status=status;
			if(WIFSTOPPED(status))member->state=JOB_STOPPED;
			else if(WIFCONTINUED(status))member->state=JOB_RUNNING;
			else{
				if(member->pid==entry->last_pid)
					entry->status=status_code(status);
				member->state=JOB_DONE;
				member->pid=0;
			}
		}
	}
	return member_state(entry);
}

static void child_changed(int number){
	(void)number;
}

static job_state wait_members(job*entry){
	struct sigaction action={.sa_handler=child_changed,.sa_flags=SA_RESTART};
	struct sigaction old_action;
	sigset_t blocked,old_mask,wait_mask;
	job_state state;
	int error;

	sigemptyset(&blocked);
	sigaddset(&blocked,SIGCHLD);
	if(sigaction(SIGCHLD,&action,&old_action)<0)return JOB_ERROR;
	if(sigprocmask(SIG_BLOCK,&blocked,&old_mask)<0){
		error=errno;
		sigaction(SIGCHLD,&old_action,NULL);
		errno=error;
		return JOB_ERROR;
	}
	wait_mask=old_mask;
	sigdelset(&wait_mask,SIGCHLD);
	while((state=poll_job(entry))==JOB_RUNNING){
		if(sigsuspend(&wait_mask)<0&&errno!=EINTR){
			state=JOB_ERROR;
			break;
		}
	}
	error=errno;
	sigaction(SIGCHLD,&old_action,NULL);
	sigprocmask(SIG_SETMASK,&old_mask,NULL);
	errno=error;
	return state;
}

void sh_terminate_children(const pid_t*children,size_t count){
	int status;

	for(size_t index=0;index<count;index++)
		if(children[index]>0)kill(children[index],SIGTERM);
	for(size_t index=0;index<count;index++)
		if(children[index]>0)kill(children[index],SIGCONT);
	for(size_t index=0;index<count;index++)
		if(children[index]>0)
			while(waitpid(children[index],&status,0)<0&&errno==EINTR);
}

static void cancel_job(job*entry){
	int status;

	for(size_t index=0;index<entry->count;index++)
		if(entry->members[index].pid>0)
			kill(entry->members[index].pid,SIGTERM);
	for(size_t index=0;index<entry->count;index++)
		if(entry->members[index].pid>0)
			kill(entry->members[index].pid,SIGCONT);
	for(size_t index=0;index<entry->count;index++){
		job_member*member=&entry->members[index];

		if(member->pid>0)
			while(waitpid(member->pid,&status,0)<0&&errno==EINTR);
		member->pid=0;
		member->state=JOB_DONE;
	}
}

void sh_reap_jobs(void){
	size_t i=0;
	while(i<job_count){
		job_state state=poll_job(&jobs[i]);

		if(state==JOB_ERROR){
			sh_fdprintf(2,"sh: cannot wait for job: %s\n",strerror(errno));
			cancel_job(&jobs[i]);
		}
		if(state==JOB_DONE||state==JOB_ERROR){
			if(sh_interactive)sh_fdprintf(
				1,"[%d] Done\t%s\n",jobs[i].id,jobs[i].command
			);
			remove_job(i);
			continue;
		}
		i++;
	}
}

static void announce_job(job*entry){
	if(!entry->id)entry->id=next_job++;
	if(sh_interactive&&!sh_in_subshell)
		sh_fdprintf(1,"[%d] %lld\n",entry->id,(long long)entry->pgid);
}

static job*add_job(pid_t pgid,pid_t last_pid,const char*command,
	const pid_t*children,size_t count){
	job*entry;
	job_member*members;
	char*text;

	if(!children||!count){
		errno=EINVAL;
		return NULL;
	}
	if(job_count>=SH_ARRAY_SIZE(jobs)){
		errno=ENOSPC;
		return NULL;
	}
	if(count>SIZE_MAX/sizeof(*members)||!(members=malloc(count*sizeof(*members)))){
		errno=ENOMEM;
		return NULL;
	}
	if(!(text=strdup(command?:"command"))){
		int error=errno;

		free(members);
		errno=error;
		return NULL;
	}
	for(size_t index=0;index<count;index++)
		members[index]=(job_member){.pid=children[index],.state=JOB_RUNNING};
	entry=&jobs[job_count];
	*entry=(job){.pgid=pgid,.last_pid=last_pid,.members=members,
		.count=count,.command=text};
	job_count++;
	return entry;
}

static int reject_job(const pid_t*children,size_t count){
	int error=errno;

	sh_fdprintf(2,"sh: cannot record job: %s\n",strerror(error));
	sh_terminate_children(children,count);
	errno=error;
	return -1;
}

int sh_add_job(
	pid_t pgid,pid_t last_pid,const char*command,
	const pid_t*children,size_t count
){
	job*entry=add_job(pgid,last_pid,command,children,count);

	if(!entry)return reject_job(children,count);
	announce_job(entry);
	return 0;
}

static int resume_job(job*entry){
	if(kill(-entry->pgid,SIGCONT)<0)return -1;
	for(size_t index=0;index<entry->count;index++)
		if(entry->members[index].state==JOB_STOPPED)
			entry->members[index].state=JOB_RUNNING;
	return 0;
}

static int foreground_job(job*entry,bool resume){
	int status;

	if(sh_interactive&&!sh_in_subshell)tcsetpgrp(0,entry->pgid);
	if((resume&&resume_job(entry)<0)||wait_members(entry)==JOB_ERROR){
		sh_fdprintf(2,"sh: cannot wait for job: %s\n",strerror(errno));
		cancel_job(entry);
		status=1;
	}else status=job_status(entry);
	if(sh_interactive&&!sh_in_subshell){
		tcsetpgrp(0,sh_pgid);
		tcsetattr(0,TCSANOW,&sh_termios);
	}
	return status;
}

int sh_wait_foreground(
	pid_t pgid,pid_t last_pid,const char*command,const pid_t*children,size_t count
){
	job*entry=add_job(pgid,last_pid,command,children,count);
	int status;

	if(!entry){
		reject_job(children,count);
		return 1;
	}
	status=foreground_job(entry,false);
	if(member_state(entry)==JOB_STOPPED)announce_job(entry);
	else remove_job((size_t)(entry-jobs));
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
	while(job_count)remove_job(job_count-1);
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
		member_state(&jobs[i])==JOB_STOPPED?"Stopped":"Running",jobs[i].command
	);
	return 0;
}

static int builtin_fg_bg(int argc,char**argv,bool foreground){
	job*entry;
	job_state state;
	int status;
	if(!sh_interactive||sh_in_subshell){
		sh_fdprintf(2,"sh: %s: no job control\n",argv[0]);
		return 1;
	}
	entry=argc<=2?find_job(argc>1?argv[1]:NULL):NULL;
	if(!entry){
		sh_fdprintf(2,"sh: no such job\n");
		return 1;
	}
	state=poll_job(entry);
	if(state==JOB_ERROR){
		sh_fdprintf(2,"sh: cannot wait for job: %s\n",strerror(errno));
		cancel_job(entry);
		remove_job((size_t)(entry-jobs));
		return 1;
	}
	if(state==JOB_DONE){
		remove_job((size_t)(entry-jobs));
		sh_fdprintf(2,"sh: no such job\n");
		return 1;
	}
	if(!foreground)return resume_job(entry)<0?1:0;
	status=foreground_job(entry,true);
	if(member_state(entry)!=JOB_STOPPED)remove_job((size_t)(entry-jobs));
	return status;
}

static int wait_job(job*entry){
	job_state state=wait_members(entry);
	int status;

	if(state==JOB_ERROR){
		sh_fdprintf(2,"sh: cannot wait for job: %s\n",strerror(errno));
		cancel_job(entry);
		status=1;
	}else status=job_status(entry);
	if(state!=JOB_STOPPED)remove_job((size_t)(entry-jobs));
	return status;
}

static int wait_operand(const char*argument){
	int wait_status;
	pid_t pid,result;
	long long number;
	char*end;
	job*entry;

	if(argument[0]=='%'){
		entry=find_job(argument);
		return entry?wait_job(entry):127;
	}
	errno=0;
	number=strtoll(argument,&end,10);
	if(errno||end==argument||*end||number<=0||number>INT_MAX)return 127;
	pid=(pid_t)number;
	for(size_t index=0;index<job_count;index++)
		if(jobs[index].last_pid==pid)return wait_job(&jobs[index]);
	do result=waitpid(pid,&wait_status,0);while(result<0&&errno==EINTR);
	return result<0?127:status_code(wait_status);
}

static int builtin_wait(int argc,char**argv){
	int status=0;

	for(int index=1;index<argc;index++)if(argv[index][0]=='-'){
		sh_fdprintf(2,"sh: wait: expected PID or %%job\n");
		return 2;
	}
	if(argc==1){
		while(job_count){
			size_t count=job_count;

			status=wait_job(&jobs[count-1]);
			if(job_count==count)return status;
		}
		return status;
	}
	for(int index=1;index<argc;index++)status=wait_operand(argv[index]);
	return status;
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

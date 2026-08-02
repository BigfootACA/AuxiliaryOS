/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

#define TASK_LIMIT 128

typedef struct task_info{
	int64_t pid,ppid,pgid,sid;
	int32_t state,reserved;
	char name[32];
}task_info;

typedef struct named_signal{
	const char*name;
	int number;
}named_signal;

static const named_signal signal_names[]={
	{"EXIT",0},{"HUP",SIGHUP},{"INT",SIGINT},{"QUIT",SIGQUIT},
	{"ILL",SIGILL},{"TRAP",SIGTRAP},{"ABRT",SIGABRT},{"BUS",SIGBUS},
	{"FPE",SIGFPE},{"KILL",SIGKILL},{"USR1",SIGUSR1},{"SEGV",SIGSEGV},
	{"USR2",SIGUSR2},{"PIPE",SIGPIPE},{"ALRM",SIGALRM},{"TERM",SIGTERM},
	{"STKFLT",SIGSTKFLT},{"CHLD",SIGCHLD},{"CONT",SIGCONT},
	{"STOP",SIGSTOP},{"TSTP",SIGTSTP},{"TTIN",SIGTTIN},{"TTOU",SIGTTOU},
	{"URG",SIGURG},{"XCPU",SIGXCPU},{"XFSZ",SIGXFSZ},
	{"VTALRM",SIGVTALRM},{"PROF",SIGPROF},{"WINCH",SIGWINCH},
	{"IO",SIGIO},{"PWR",SIGPWR},{"SYS",SIGSYS},{"RTMIN",34},{"RTMAX",64},
};

static int read_tasks(task_info**result){
	intn_t count;
	task_info*tasks=malloc(TASK_LIMIT*sizeof(*tasks));
	if(!tasks){perror_msg(NULL);return -1;}
	count=syscall(65537,(uintn_t)tasks,TASK_LIMIT);
	if(count<0){
		free(tasks);
		error_msg("cannot read process table");
		return -1;
	}
	*result=tasks;
	return (int)count;
}

static void sort_tasks(task_info*tasks,size_t count){
	size_t i,j,best;
	for(i=0;i<count;i++){
		best=i;
		for(j=i+1;j<count;j++)
			if(tasks[j].pid>tasks[best].pid)best=j;
		if(best!=i){
			task_info swap=tasks[i];
			tasks[i]=tasks[best];
			tasks[best]=swap;
		}
	}
}

static bool omitted_pid(pid_t pid,const pid_t*omit,size_t count){
	size_t i;
	for(i=0;i<count;i++)if(omit[i]==pid)return true;
	return false;
}

static int add_omitted_pid(
	const char*value,pid_t*omit,size_t*count
){
	long long number;
	if(!strcmp(value,"%PPID"))number=getppid();
	else if(!isdigit((unsigned char)*value)||
	        !parse_ll(value,&number)||number<0){
		error_msg("invalid process id '%s'",value);
		return -1;
	}
	omit[(*count)++]=(pid_t)number;
	return 0;
}

static int parse_pidof_options(
	int argc,char**argv,int*index,bool*single,bool*quiet,const char**separator,
	pid_t*omit,size_t*omit_count
){
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i];
		int j;
		if(option_end(arg)){i++;break;}
		for(j=1;arg[j];j++){
			const char*value;
			if(arg[j]=='s'){*single=true;continue;}
			if(arg[j]=='q'){*quiet=true;continue;}
			if(arg[j]!='o'&&arg[j]!='S'){
				error_msg("invalid option -- '%c'",arg[j]);
				return -1;
			}
			if(arg[j+1])value=arg+j+1;
			else if(++i<argc)value=argv[i];
			else{
				error_msg("option requires an argument -- '%c'",arg[j]);
				return -1;
			}
			if(arg[j]=='S')*separator=value;
			else if(add_omitted_pid(value,omit,omit_count)<0)return -1;
			break;
		}
		i++;
	}
	*index=i;
	return 0;
}

static int emit_pid(pid_t pid,const char*separator,bool*first){
	char text[32];
	int len=snprintf(text,sizeof(text),"%lld",(long long)pid);
	if(!*first&&full_write(1,separator,strlen(separator))<0)return -1;
	if(len<0||full_write(1,text,(size_t)len)<0)return -1;
	*first=false;
	return 0;
}

int pidof_main(int argc,char**argv){
	task_info*tasks;
	pid_t*omit,current=getpid();
	size_t omit_count=0,j;
	bool single=false,quiet=false,first=true,found=false;
	const char*separator=" ";
	int i,count,status=1;
	if(!(omit=calloc((size_t)argc,sizeof(*omit)))){perror_msg(NULL);return 1;}
	if(parse_pidof_options(
		argc,argv,&i,&single,&quiet,&separator,omit,&omit_count
	)<0)goto out_omit;
	if(i==argc)goto out_omit;
	if((count=read_tasks(&tasks))<0)goto out_omit;
	sort_tasks(tasks,(size_t)count);
	for(;i<argc;i++)for(j=0;j<(size_t)count;j++){
		pid_t pid=(pid_t)tasks[j].pid;
		if(pid==current||omitted_pid(pid,omit,omit_count))continue;
		if(strcmp(tasks[j].name,argv[i]))continue;
		if(!quiet&&emit_pid(pid,separator,&first)<0){perror_msg(NULL);goto out_tasks;}
		found=true;
		if(single)goto done;
	}
	done:
	if(found){
		if(!quiet&&full_write(1,"\n",1)<0){perror_msg(NULL);goto out_tasks;}
		status=0;
	}
	out_tasks:
	free(tasks);
	out_omit:
	free(omit);
	return status;
}

static int signal_number(const char*name){
	long long number;
	size_t i;
	if(!strncasecmp(name,"SIG",3))name+=3;
	if(isdigit((unsigned char)*name)&&parse_ll(name,&number)&&number<=64)
		return (int)number;
	for(i=0;i<ARRAY_SIZE(signal_names);i++)
		if(!strcasecmp(name,signal_names[i].name))return signal_names[i].number;
	if(!strcasecmp(name,"IOT"))return SIGABRT;
	if(!strcasecmp(name,"CLD"))return SIGCHLD;
	if(!strcasecmp(name,"POLL"))return SIGIO;
	return -1;
}

static int list_signal_names(void){
	size_t i;
	for(i=1;i<ARRAY_SIZE(signal_names);i++)
		if(printf("%2d) %s\n",signal_names[i].number,signal_names[i].name)<0)
			return 1;
	return 0;
}

static int parse_killall_options(
	int argc,char**argv,int*index,int*sig,bool*quiet,bool*ignore_case,
	bool*process_group,bool*interactive,bool*verbose
){
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i];
		const char*value;
		int number;
		if(option_end(arg)){i++;break;}
		if(!strcmp(arg,"-l"))return list_signal_names()==0?1:-1;
		if(!strncmp(arg,"-s",2)){
			value=arg+2;
			if(!*value&&++i<argc)value=argv[i];
			if(!*value){error_msg("option requires an argument -- 's'");return -1;}
			number=signal_number(value);
			if(number<0){error_msg("bad signal name '%s'",value);return -1;}
			*sig=number;
			i++;
			continue;
		}
		number=signal_number(arg+1);
		if(number>=0){*sig=number;i++;continue;}
		if(arg[1]=='I'||arg[1]=='g'||arg[1]=='i'||arg[1]=='q'||
		   arg[1]=='v'){
			for(int j=1;arg[j];j++){
				if(arg[j]=='I')*ignore_case=true;
				else if(arg[j]=='g')*process_group=true;
				else if(arg[j]=='i')*interactive=true;
				else if(arg[j]=='q')*quiet=true;
				else if(arg[j]=='v')*verbose=true;
				else{error_msg("invalid option -- '%c'",arg[j]);return -1;}
			}
			i++;
			continue;
		}
		error_msg("bad signal name '%s'",arg+1);return -1;
	}
	*index=i;
	return 0;
}

static bool confirm_kill(const char*name,pid_t pid){
	char prompt[192];
	char answer=0,discard;
	int length=snprintf(prompt,sizeof(prompt),"Kill %s(%lld)? (y/N) ",
		name,(long long)pid);
	if(length<0||(size_t)length>=sizeof(prompt)||
	   full_write(2,prompt,(size_t)length)<0)return false;
	if(read(0,&answer,1)!=1)return false;
	while(answer!='\n'&&read(0,&discard,1)==1)if(discard=='\n')break;
	return answer=='y'||answer=='Y';
}

static bool pid_seen(pid_t pid,const pid_t*seen,size_t count){
	for(size_t i=0;i<count;i++)if(seen[i]==pid)return true;
	return false;
}

int killall_main(int argc,char**argv){
	task_info*tasks;
	pid_t signaled_groups[TASK_LIMIT];
	size_t group_count=0;
	pid_t current=getpid();
	bool quiet=false,ignore_case=false,process_group=false;
	bool interactive=false,verbose=false;
	int i,j,count,sig=SIGTERM,status=0,parsed;
	parsed=parse_killall_options(
		argc,argv,&i,&sig,&quiet,&ignore_case,&process_group,&interactive,&verbose
	);
	if(parsed<0)return 1;
	if(parsed>0)return 0;
	if(i==argc){error_msg("usage: killall [-lq] [-SIG] PROCESS_NAME...");return 1;}
	if((count=read_tasks(&tasks))<0)return 1;
	for(;i<argc;i++){
		bool killed=false;
		for(j=0;j<count;j++){
			pid_t pid=(pid_t)tasks[j].pid;
			pid_t target=process_group?-(pid_t)tasks[j].pgid:pid;
			if(pid==current||(ignore_case?strcasecmp(tasks[j].name,argv[i]):
			   strcmp(tasks[j].name,argv[i])))continue;
			if(process_group&&pid_seen((pid_t)tasks[j].pgid,signaled_groups,group_count)){
				killed=true;continue;
			}
			if(interactive&&!confirm_kill(tasks[j].name,pid))continue;
			if(kill(target,sig)<0){perror_msg(argv[i]);status=1;continue;}
			if(process_group&&group_count<TASK_LIMIT)
				signaled_groups[group_count++]=(pid_t)tasks[j].pgid;
			if(verbose)error_msg("Killed %s(%lld) with signal %d",
				tasks[j].name,(long long)pid,sig);
			killed=true;
		}
		if(!killed){
			if(!quiet)error_msg("%s: no process killed",argv[i]);
			status=1;
		}
	}
	free(tasks);
	return status;
}

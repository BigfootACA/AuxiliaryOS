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
	int argc,char**argv,int*index,bool*single,pid_t*omit,size_t*omit_count
){
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i];
		int j;
		if(option_end(arg)){i++;break;}
		for(j=1;arg[j];j++){
			const char*value;
			if(arg[j]=='s'){*single=true;continue;}
			if(arg[j]!='o'){
				error_msg("invalid option -- '%c'",arg[j]);
				return -1;
			}
			if(arg[j+1])value=arg+j+1;
			else if(++i<argc)value=argv[i];
			else{
				error_msg("option requires an argument -- 'o'");
				return -1;
			}
			if(add_omitted_pid(value,omit,omit_count)<0)return -1;
			break;
		}
		i++;
	}
	*index=i;
	return 0;
}

static int emit_pid(pid_t pid,bool*first){
	char text[32];
	int len=snprintf(text,sizeof(text),"%lld",(long long)pid);
	if(!*first&&full_write(1," ",1)<0)return -1;
	if(len<0||full_write(1,text,(size_t)len)<0)return -1;
	*first=false;
	return 0;
}

int pidof_main(int argc,char**argv){
	task_info*tasks;
	pid_t*omit,current=getpid();
	size_t omit_count=0,j;
	bool single=false,first=true,found=false;
	int i,count,status=1;
	if(!(omit=calloc((size_t)argc,sizeof(*omit)))){perror_msg(NULL);return 1;}
	if(parse_pidof_options(
		argc,argv,&i,&single,omit,&omit_count
	)<0)goto out_omit;
	if(i==argc)goto out_omit;
	if((count=read_tasks(&tasks))<0)goto out_omit;
	sort_tasks(tasks,(size_t)count);
	for(;i<argc;i++)for(j=0;j<(size_t)count;j++){
		pid_t pid=(pid_t)tasks[j].pid;
		if(pid==current||omitted_pid(pid,omit,omit_count))continue;
		if(strcmp(tasks[j].name,argv[i]))continue;
		if(emit_pid(pid,&first)<0){perror_msg(NULL);goto out_tasks;}
		found=true;
		if(single)goto done;
	}
	done:
	if(found){
		if(full_write(1,"\n",1)<0){perror_msg(NULL);goto out_tasks;}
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
	int argc,char**argv,int*index,int*sig,bool*quiet
){
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i];
		const char*value;
		int number;
		if(option_end(arg)){i++;break;}
		if(!strcmp(arg,"-q")){*quiet=true;i++;continue;}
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
		if(number<0){error_msg("bad signal name '%s'",arg+1);return -1;}
		*sig=number;
		i++;
	}
	*index=i;
	return 0;
}

int killall_main(int argc,char**argv){
	task_info*tasks;
	pid_t current=getpid();
	bool quiet=false;
	int i,j,count,sig=SIGTERM,status=0,parsed;
	parsed=parse_killall_options(argc,argv,&i,&sig,&quiet);
	if(parsed<0)return 1;
	if(parsed>0)return 0;
	if(i==argc){error_msg("usage: killall [-lq] [-SIG] PROCESS_NAME...");return 1;}
	if((count=read_tasks(&tasks))<0)return 1;
	for(;i<argc;i++){
		bool killed=false;
		for(j=0;j<count;j++){
			pid_t pid=(pid_t)tasks[j].pid;
			if(pid==current||strcmp(tasks[j].name,argv[i]))continue;
			if(kill(pid,sig)<0){perror_msg(argv[i]);status=1;continue;}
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

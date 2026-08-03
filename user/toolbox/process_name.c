/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>
#include<regex.h>

#define TASK_LIMIT 128
#define TASK_ZOMBIE_STATE 6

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

typedef struct pid_list{
	pid_t*values;
	size_t count,capacity;
}pid_list;

static int append_pid(pid_list*list,pid_t pid){
	pid_t*values;
	size_t capacity;
	if(list->count<list->capacity){
		list->values[list->count++]=pid;
		return 0;
	}
	capacity=list->capacity?list->capacity*2:8;
	if(capacity<list->capacity||capacity>SIZE_MAX/sizeof(*values)){
		errno=ENOMEM;
		return -1;
	}
	if(!(values=realloc(list->values,capacity*sizeof(*values))))return -1;
	list->values=values,list->capacity=capacity;
	list->values[list->count++]=pid;
	return 0;
}

static int add_omitted_pid_token(
	const char*start,size_t length,const char*argument,pid_list*omit
){
	unsigned long long number=0;
	if(length==5&&!memcmp(start,"%PPID",5))number=(unsigned)getppid();
	else{
		if(!length)goto invalid;
		for(size_t i=0;i<length;i++){
			unsigned digit=(unsigned char)start[i]-'0';
			if(digit>9||number>((unsigned long long)INT_MAX-digit)/10)
				goto invalid;
			number=number*10+digit;
		}
	}
	if(append_pid(omit,(pid_t)number)<0){perror_msg(NULL);return -1;}
	return 0;
	invalid:
	error_msg("invalid process id list '%s'",argument);
	return -1;
}

static int add_omitted_pids(const char*argument,pid_list*omit){
	const char*start=argument;
	for(const char*at=argument;;at++)if(!*at||*at==','){
		if(add_omitted_pid_token(start,(size_t)(at-start),argument,omit)<0)
			return -1;
		if(!*at)return 0;
		start=at+1;
	}
}

static int parse_pidof_options(
	int argc,char**argv,int*index,bool*single,bool*quiet,const char**separator,
	pid_list*omit
){
	static const struct option long_options[]={
		{"help",no_argument,NULL,1},
		{"omit-pid",required_argument,NULL,'o'},
		{"quiet",no_argument,NULL,'q'},
		{"separator",required_argument,NULL,'S'},
		{"single-shot",no_argument,NULL,'s'},
		{NULL,0,NULL,0},
	};
	int option;
	optind=0;
	while((option=getopt_long(
		argc,argv,"o:qS:s",long_options,NULL
	))!=-1)switch(option){
		case 'o':if(add_omitted_pids(optarg,omit)<0)return -1;break;
		case 'q':*quiet=true;break;
		case 'S':*separator=optarg;break;
		case 's':*single=true;break;
		case 1:return toolbox_print_help("pidof")<0?-1:1;
		default:return -1;
	}
	*index=optind;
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
	pid_t current=getpid();
	pid_list omit={0};
	size_t j;
	bool single=false,quiet=false,first=true,found=false;
	const char*separator=" ";
	int i,count,status=1,parsed;
	parsed=parse_pidof_options(
		argc,argv,&i,&single,&quiet,&separator,&omit
	);
	if(parsed<0)goto out_omit;
	if(parsed>0){status=0;goto out_omit;}
	if(i==argc)goto out_omit;
	if((count=read_tasks(&tasks))<0)goto out_omit;
	sort_tasks(tasks,(size_t)count);
	for(;i<argc;i++)for(j=0;j<(size_t)count;j++){
		pid_t pid=(pid_t)tasks[j].pid;
		if(pid==current||omitted_pid(pid,omit.values,omit.count))continue;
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
	free(omit.values);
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
	bool*process_group,bool*interactive,bool*regexp,bool*verbose,bool*wait
){
	static const struct option long_options[]={
		{"help",no_argument,NULL,1},
		{"ignore-case",no_argument,NULL,'I'},
		{"interactive",no_argument,NULL,'i'},
		{"list",no_argument,NULL,'l'},
		{"process-group",no_argument,NULL,'g'},
		{"quiet",no_argument,NULL,'q'},
		{"regexp",no_argument,NULL,'r'},
		{"signal",required_argument,NULL,'s'},
		{"verbose",no_argument,NULL,'v'},
		{"wait",no_argument,NULL,'w'},
		{NULL,0,NULL,0},
	};
	int number,option;
	optind=0;
	while((option=getopt_long(
		argc,argv,"Igilqrs:vw",long_options,NULL
	))!=-1)switch(option){
		case 'I':*ignore_case=true;break;
		case 'g':*process_group=true;break;
		case 'i':*interactive=true;break;
		case 'l':return list_signal_names()==0?1:-1;
		case 'q':*quiet=true;break;
		case 'r':*regexp=true;break;
		case 's':
			number=signal_number(optarg);
			if(number<0){error_msg("bad signal name '%s'",optarg);return -1;}
			*sig=number;
			break;
		case 'v':*verbose=true;break;
		case 'w':*wait=true;break;
		case 1:return toolbox_print_help("killall")<0?-1:1;
		default:return -1;
	}
	*index=optind;
	return 0;
}

typedef struct killall_arguments{
	char**values;
	char**owned;
	size_t owned_count;
}killall_arguments;

static int prepare_killall_arguments(
	int argc,char**argv,killall_arguments*arguments
){
	bool parsing=true;
	arguments->values=calloc((size_t)argc+1,sizeof(*arguments->values));
	arguments->owned=calloc((size_t)argc,sizeof(*arguments->owned));
	if(!arguments->values||!arguments->owned)goto fail;
	for(int i=0;i<argc;i++){
		const char*arg=argv[i];
		char*replacement;
		size_t length;
		if(i>0&&parsing&&option_end(arg))parsing=false;
		if(i==0||!parsing||arg[0]!='-'||!arg[1]||arg[1]=='-'||
		   signal_number(arg+1)<0){
			arguments->values[i]=argv[i];
			continue;
		}
		length=strlen(arg+1);
		if(length>SIZE_MAX-10){errno=ENOMEM;goto fail;}
		if(!(replacement=malloc(length+10)))goto fail;
		snprintf(replacement,length+10,"--signal=%s",arg+1);
		arguments->values[i]=replacement;
		arguments->owned[arguments->owned_count++]=replacement;
	}
	return 0;
	fail:
	for(size_t i=0;i<arguments->owned_count;i++)free(arguments->owned[i]);
	free(arguments->owned),free(arguments->values);
	arguments->owned=NULL,arguments->values=NULL,arguments->owned_count=0;
	return -1;
}

static void free_killall_arguments(killall_arguments*arguments){
	for(size_t i=0;i<arguments->owned_count;i++)free(arguments->owned[i]);
	free(arguments->owned);
	free(arguments->values);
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

static int wait_for_pids(pid_t*pids,size_t count){
	while(count){
		task_info*tasks;
		int task_count=read_tasks(&tasks);
		size_t remaining=0;
		if(task_count<0)return -1;
		for(size_t i=0;i<count;i++){
			bool alive=false;
			for(int j=0;j<task_count;j++)if(tasks[j].pid==pids[i]){
				alive=tasks[j].state<TASK_ZOMBIE_STATE;
				break;
			}
			if(alive)pids[remaining++]=pids[i];
		}
		free(tasks);
		count=remaining;
		if(count&&usleep(100000)<0&&errno!=EINTR){perror_msg(NULL);return -1;}
	}
	return 0;
}

int killall_main(int argc,char**argv){
	task_info*tasks;
	killall_arguments arguments={0};
	pid_t signaled_groups[TASK_LIMIT],waited_pids[TASK_LIMIT];
	size_t group_count=0,waited_count=0;
	pid_t current=getpid();
	bool quiet=false,ignore_case=false,process_group=false;
	bool interactive=false,regexp=false,verbose=false,wait=false;
	int i,j,count,sig=SIGTERM,status=0,parsed;
	if(prepare_killall_arguments(argc,argv,&arguments)<0){perror_msg(NULL);return 1;}
	argv=arguments.values;
	parsed=parse_killall_options(
		argc,argv,&i,&sig,&quiet,&ignore_case,&process_group,&interactive,
		&regexp,&verbose,&wait
	);
	if(parsed<0){status=1;goto out_arguments;}
	if(parsed>0)goto out_arguments;
	if(i==argc){
		error_msg("usage: killall [OPTION]... NAME...");
		status=1;
		goto out_arguments;
	}
	if((count=read_tasks(&tasks))<0){status=1;goto out_arguments;}
	for(;i<argc;i++){
		bool killed=false;
		regex_t expression;
		bool compiled=false;
		if(regexp){
			char message[128];
			int result=regcomp(&expression,argv[i],REG_EXTENDED|REG_NOSUB|
				(ignore_case?REG_ICASE:0));
			if(result!=0){
				regerror(result,&expression,message,sizeof(message));
				error_msg("bad regular expression '%s': %s",argv[i],message);
				status=1;
				continue;
			}
			compiled=true;
		}
		for(j=0;j<count;j++){
			pid_t pid=(pid_t)tasks[j].pid;
			pid_t target=process_group?-(pid_t)tasks[j].pgid:pid;
			bool matches=regexp?regexec(&expression,tasks[j].name,0,NULL,0)==0:
				(ignore_case?!strcasecmp(tasks[j].name,argv[i]):
				 !strcmp(tasks[j].name,argv[i]));
			if(pid==current||!matches)continue;
			if(process_group&&pid_seen((pid_t)tasks[j].pgid,signaled_groups,group_count)){
				killed=true;
				if(wait&&!pid_seen(pid,waited_pids,waited_count)&&
				   waited_count<TASK_LIMIT)waited_pids[waited_count++]=pid;
				continue;
			}
			if(interactive&&!confirm_kill(tasks[j].name,pid))continue;
			if(kill(target,sig)<0){perror_msg(argv[i]);status=1;continue;}
			if(process_group&&group_count<TASK_LIMIT)
				signaled_groups[group_count++]=(pid_t)tasks[j].pgid;
			if(wait&&!pid_seen(pid,waited_pids,waited_count)&&
			   waited_count<TASK_LIMIT)waited_pids[waited_count++]=pid;
			if(verbose)error_msg("Killed %s(%lld) with signal %d",
				tasks[j].name,(long long)pid,sig);
			killed=true;
		}
		if(compiled)regfree(&expression);
		if(!killed){
			if(!quiet)error_msg("%s: no process killed",argv[i]);
			status=1;
		}
	}
	free(tasks);
	if(wait&&waited_count&&wait_for_pids(waited_pids,waited_count)<0)status=1;
	out_arguments:
	free_killall_arguments(&arguments);
	return status;
}

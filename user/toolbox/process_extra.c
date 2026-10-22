/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

#define TASK_LIMIT 128

typedef struct process_task{
	int64_t pid,ppid,pgid,sid;
	int32_t state,reserved;
	char name[32];
}process_task;

typedef struct timeout_signal{
	const char*name;
	int number;
}timeout_signal;

static const timeout_signal timeout_signals[]={
	{"EXIT",0},{"HUP",SIGHUP},{"INT",SIGINT},{"QUIT",SIGQUIT},{"ILL",SIGILL},
	{"TRAP",SIGTRAP},{"ABRT",SIGABRT},{"BUS",SIGBUS},{"FPE",SIGFPE},
	{"KILL",SIGKILL},{"USR1",SIGUSR1},{"SEGV",SIGSEGV},
	{"USR2",SIGUSR2},{"PIPE",SIGPIPE},{"ALRM",SIGALRM},
	{"TERM",SIGTERM},{"STKFLT",SIGSTKFLT},{"CHLD",SIGCHLD},{"CONT",SIGCONT},
	{"STOP",SIGSTOP},{"TSTP",SIGTSTP},{"TTIN",SIGTTIN},
	{"TTOU",SIGTTOU},{"URG",SIGURG},{"XCPU",SIGXCPU},{"XFSZ",SIGXFSZ},
	{"VTALRM",SIGVTALRM},{"PROF",SIGPROF},{"WINCH",SIGWINCH},
	{"IO",SIGIO},{"PWR",SIGPWR},{"SYS",SIGSYS},
};

static int process_tasks(process_task*tasks){
	intn_t count=syscall(65537,(uintn_t)tasks,TASK_LIMIT);
	if(count<0){error_msg("cannot read process table");return -1;}
	return (int)count;
}

static void sort_process_tasks(process_task*tasks,size_t count){
	for(size_t i=0;i<count;i++){
		size_t best=i;
		for(size_t j=i+1;j<count;j++)
			if(tasks[j].pid<tasks[best].pid)best=j;
		if(best!=i){
			process_task swap=tasks[i];
			tasks[i]=tasks[best];
			tasks[best]=swap;
		}
	}
}

static int task_index(const process_task*tasks,size_t count,pid_t pid){
	for(size_t i=0;i<count;i++)if(tasks[i].pid==pid)return (int)i;
	return -1;
}

static size_t child_count(
	const process_task*tasks,size_t count,pid_t parent,const bool*shown
){
	size_t children=0;
	for(size_t i=0;i<count;i++)
		if(!shown[i]&&tasks[i].ppid==parent&&tasks[i].pid!=parent)children++;
	return children;
}

static int print_process_tree(
	const process_task*tasks,size_t count,size_t index,const char*prefix,
	bool last,bool root,bool pids,bool pgids,bool unicode,bool shown[TASK_LIMIT]
){
	char next_prefix[512];
	size_t children,seen=0;
	int length;
	if(shown[index])return 0;
	shown[index]=true;
	if(!root&&printf("%s%s",prefix,last?(unicode?"└─":"`-"):
	   (unicode?"├─":"|-"))<0)return -1;
	if(pgids){
		if(printf("%s(%lld,%lld)\n",tasks[index].name,tasks[index].pid,
		   tasks[index].pgid)<0)return -1;
	}else if(pids){
		if(printf("%s(%lld)\n",tasks[index].name,tasks[index].pid)<0)return -1;
	}else if(printf("%s\n",tasks[index].name)<0)return -1;
	length=snprintf(
		next_prefix,sizeof(next_prefix),"%s%s",prefix,
		root?"":(last?"  ":(unicode?"│ ":"| "))
	);
	if(length<0||(size_t)length>=sizeof(next_prefix)){errno=EOVERFLOW;return -1;}
	children=child_count(tasks,count,(pid_t)tasks[index].pid,shown);
	for(size_t i=0;i<count;i++){
		if(shown[i]||tasks[i].ppid!=tasks[index].pid||
		   tasks[i].pid==tasks[index].pid)continue;
		seen++;
		if(print_process_tree(
			tasks,count,i,next_prefix,seen==children,false,pids,pgids,unicode,shown
		)<0)return -1;
	}
	return 0;
}

static int print_parent_chain(
	const process_task*tasks,size_t count,size_t index,bool pids,bool pgids,bool unicode
){
	int parent=task_index(tasks,count,(pid_t)tasks[index].ppid);
	if(parent>=0&&parent!=(int)index){
		if(print_parent_chain(tasks,count,(size_t)parent,pids,pgids,unicode)<0)return -1;
		if(printf("%s",unicode?"───":"---")<0)return -1;
	}
	if(pgids)return printf("%s(%lld,%lld)",tasks[index].name,
		(long long)tasks[index].pid,(long long)tasks[index].pgid)<0?-1:0;
	if(pids)return printf("%s(%lld)",tasks[index].name,
		(long long)tasks[index].pid)<0?-1:0;
	return printf("%s",tasks[index].name)<0?-1:0;
}

int pstree_main(int argc,char**argv){
	process_task*tasks;
	bool shown[TASK_LIMIT]={0},pids=false,pgids=false,parents=false;
	bool unicode=false,parsing=true;
	const char*operand=NULL;
	long long requested=1;
	int count,index,status=1;
	for(int i=1;i<argc;i++){
		if(parsing&&option_end(argv[i])){parsing=false;continue;}
		if(!parsing||argv[i][0]!='-'||!argv[i][1]){
			if(operand){error_msg("too many arguments");return 1;}
			operand=argv[i];continue;
		}
		for(int at=1;argv[i][at];at++){
			if(argv[i][at]=='p')pids=true;
			else if(argv[i][at]=='g'){pgids=true;pids=true;}
			else if(argv[i][at]=='s')parents=true;
			else if(argv[i][at]=='A')unicode=false;
			else if(argv[i][at]=='U')unicode=true;
			else{error_msg("invalid option -- '%c'",argv[i][at]);return 1;}
		}
	}
	if(operand&&!strcmp(operand,"root"))requested=0;
	else if(operand&&(!parse_ll(operand,&requested)||requested<0)){
		error_msg("invalid pid '%s'",operand);
		return 1;
	}
	if(!(tasks=malloc(TASK_LIMIT*sizeof(*tasks)))){perror_msg(NULL);return 1;}
	if((count=process_tasks(tasks))<0)goto out;
	sort_process_tasks(tasks,(size_t)count);
	if(requested==0){
		size_t roots=0,seen=0;
		if(printf(pgids?"?(0,0)\n":pids?"?(0)\n":"?\n")<0){perror_msg(NULL);goto out;}
		for(int at=0;at<count;at++)if(tasks[at].ppid==0)roots++;
		for(int at=0;at<count;at++)if(tasks[at].ppid==0){
			seen++;
			if(print_process_tree(
				tasks,(size_t)count,(size_t)at,"",seen==roots,false,pids,pgids,
				unicode,shown
			)<0){perror_msg(NULL);goto out;}
		}
		status=0;
		goto out;
	}
	index=task_index(tasks,(size_t)count,(pid_t)requested);
	if(index<0){status=0;goto out;}
	if(parents){
		if(print_parent_chain(tasks,(size_t)count,(size_t)index,pids,pgids,unicode)<0||
		   putchar('\n')<0)perror_msg(NULL);
		else status=0;
	}else if(print_process_tree(
		tasks,(size_t)count,(size_t)index,"",true,true,pids,pgids,unicode,shown
	)<0)perror_msg(NULL);
	else status=0;
	out:
	free(tasks);
	return status;
}

static int timeout_signal_number(const char*name){
	long long number;
	if(!strncasecmp(name,"SIG",3))name+=3;
	if(parse_ll(name,&number)&&number>=0&&number<=64)return (int)number;
	if(!strncasecmp(name,"RTMIN",5)){
		if(!name[5])return 34;
		if(name[5]=='+'&&parse_ll(name+6,&number)&&number>=0&&number<=30)
			return 34+(int)number;
		return -1;
	}
	if(!strncasecmp(name,"RTMAX",5)){
		if(!name[5])return 64;
		if(name[5]=='-'&&parse_ll(name+6,&number)&&number>=0&&number<=30)
			return 64-(int)number;
		return -1;
	}
	for(size_t i=0;i<ARRAY_SIZE(timeout_signals);i++)
		if(!strcasecmp(name,timeout_signals[i].name))
			return timeout_signals[i].number;
	return -1;
}

static bool timeout_number(const char*text,const char**end_out,double*out){
	const char*p=text;
	double value=0.0,scale=0.1;
	bool digit=false;
	int exponent=0,sign=1;
	if(*p=='+')p++;
	else if(*p=='-')return false;
	while(isdigit((unsigned char)*p)){
		value=value*10.0+(double)(*p++-'0');
		digit=true;
	}
	if(*p=='.'){
		p++;
		while(isdigit((unsigned char)*p)){
			value+=(double)(*p++-'0')*scale;
			scale/=10.0;
			digit=true;
		}
	}
	if(!digit)return false;
	if(*p=='e'||*p=='E'){
		p++;
		if(*p=='+'||*p=='-'){if(*p++=='-')sign=-1;}
		if(!isdigit((unsigned char)*p))return false;
		while(isdigit((unsigned char)*p)){
			if(exponent<309){
				exponent=exponent*10+(*p-'0');
				if(exponent>309)exponent=309;
			}
			p++;
		}
		if(exponent>=309)value=sign>0?__builtin_inf():0.0;
		else while(exponent-->0)value=sign>0?value*10.0:value/10.0;
	}
	*end_out=p;
	*out=value;
	return true;
}

static bool timeout_duration(const char*text,double*seconds){
	const char*end;
	double value,scale=1.0;
	if(!text||!*text)return false;
	if(!strncasecmp(text,"infinity",8)){
		value=__builtin_inf();end=text+8;
	}else if(!strncasecmp(text,"inf",3)){
		value=__builtin_inf();end=text+3;
	}else if(!timeout_number(text,&end,&value))return false;
	if(*end&&end[1])return false;
	if(!*end||*end=='s')scale=1.0;
	else if(*end=='m')scale=60.0;
	else if(*end=='h')scale=3600.0;
	else if(*end=='d')scale=86400.0;
	else return false;
	*seconds=value*scale;
	return true;
}

static int timeout_sleep(double seconds){
	while(seconds>0.0){
		double part=MIN(seconds,3600.0);
		unsigned usec=(unsigned)(part*1000000.0);
		if(!usec)usec=1;
		if(usleep(usec)<0){
			if(errno==EINTR)continue;
			return -1;
		}
		seconds-=part;
	}
	return 0;
}

static int parse_timeout_options(
	int argc,char**argv,int*index,int*sig,double*kill_after,bool*foreground,
	bool*preserve,bool*verbose
){
	static const struct option long_options[]={
		{"foreground",no_argument,NULL,'f'},
		{"help",no_argument,NULL,1},
		{"kill-after",required_argument,NULL,'k'},
		{"preserve-status",no_argument,NULL,'p'},
		{"signal",required_argument,NULL,'s'},
		{"verbose",no_argument,NULL,'v'},
		{NULL,0,NULL,0},
	};
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"+fk:ps:v",long_options,NULL))!=-1)
		switch(option){
			case 'f':*foreground=true;break;
			case 'p':*preserve=true;break;
			case 'v':*verbose=true;break;
			case 's':
				if((*sig=timeout_signal_number(optarg))<0){
					error_msg("unknown signal '%s'",optarg);return -1;
				}
				break;
			case 'k':
				if(!timeout_duration(optarg,kill_after)){
					error_msg("invalid time interval '%s'",optarg);return -1;
				}
				break;
			case 1:return toolbox_print_help("timeout")<0?-1:1;
			default:return -1;
		}
	*index=optind;
	return 0;
}

static int command_status(int status){
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	return 1;
}

static int wait_for(pid_t pid,int*status){
	pid_t result;
	do result=waitpid(pid,status,0);while(result<0&&errno==EINTR);
	return result==pid?0:-1;
}

static void timeout_watchdog_error(int notice,pid_t target){
	char event='E';
	(void)full_write(notice,&event,1);
	(void)kill(target,SIGKILL);
	exit(125);
}

int timeout_main(int argc,char**argv){
	double duration,kill_after=0.0;
	pid_t command,watchdog=-1;
	bool foreground=false,preserve=false,verbose=false,timed_out=false;
	int index,parsed,sig=SIGTERM,status,watch_status=0,notice[2]={-1,-1};
	char event=0;
	parsed=parse_timeout_options(
		argc,argv,&index,&sig,&kill_after,&foreground,&preserve,&verbose
	);
	if(parsed)return parsed<0?1:0;
	if(argc-index<2){
		error_msg("usage: timeout [-fpv] [-s SIG] [-k SECS] SECS PROG ARGS");
		return 1;
	}
	if(!timeout_duration(argv[index],&duration)){
		error_msg("invalid time interval '%s'",argv[index]);return 1;
	}
	index++;
	if(duration>0.0&&pipe(notice)<0){perror_msg(NULL);return 125;}
	if((command=fork())<0){
		perror_msg(NULL);
		if(notice[0]>=0){close(notice[0]);close(notice[1]);}
		return 125;
	}
	if(command==0){
		int saved;
		if(notice[0]>=0){close(notice[0]);close(notice[1]);}
		if(!foreground)(void)setpgid(0,0);
		execvp(argv[index],argv+index);
		saved=errno;
		perror_msg(argv[index]);
		exit(saved==ENOENT?127:126);
	}
	if(!foreground)(void)setpgid(command,command);
	if(duration>0.0&&(watchdog=fork())<0){
		perror_msg(NULL);(void)kill(foreground?command:-command,SIGKILL);
		close(notice[0]);close(notice[1]);
		(void)wait_for(command,&status);return 125;
	}
	if(watchdog==0){
		pid_t target=foreground?command:-command;
		close(notice[0]);
		if(timeout_sleep(duration)<0)timeout_watchdog_error(notice[1],target);
		/*
		 * Said before it is sent, as GNU timeout does: the command ended by
		 * it, the parent kills this watchdog at once, which would else go
		 * before it had said so.
		 */
		if(verbose)error_msg("sending signal %d to command '%s'",sig,argv[index]);
		if(kill(target,sig)<0){
			if(errno!=ESRCH)timeout_watchdog_error(notice[1],target);
			exit(errno==ESRCH?0:125);
		}
		event='T';
		(void)full_write(notice[1],&event,1);
		if(kill_after>0.0){
			if(timeout_sleep(kill_after)<0)
				timeout_watchdog_error(notice[1],target);
			if(verbose)error_msg("sending signal %d to command '%s'",SIGKILL,argv[index]);
			if(kill(target,SIGKILL)<0&&errno!=ESRCH)timeout_watchdog_error(notice[1],target);
		}
		exit(0);
	}
	if(notice[1]>=0)close(notice[1]);
	if(wait_for(command,&status)<0){
		perror_msg(NULL);status=1;
		if(watchdog>0)(void)kill(watchdog,SIGKILL);
	}else status=command_status(status);
	if(watchdog>0){
		(void)kill(watchdog,SIGKILL);
		(void)wait_for(watchdog,&watch_status);
		for(;;){
			char next;
			ssize_t got=read(notice[0],&next,1);
			if(got<0&&errno==EINTR)continue;
			if(got!=1)break;
			event=next;
		}
		if(event=='E'||(WIFEXITED(watch_status)&&WEXITSTATUS(watch_status)==125))
			status=125;
		else timed_out=event=='T';
		close(notice[0]);
	}
	if(timed_out&&!preserve&&status!=128+SIGKILL)return 124;
	return status;
}

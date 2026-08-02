/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct signal_name{
	const char*name;
	int number;
}signal_name;

static const signal_name signals[]={
	{"EXIT",0},{"HUP",SIGHUP},{"INT",SIGINT},{"QUIT",SIGQUIT},
	{"ILL",SIGILL},{"TRAP",SIGTRAP},{"ABRT",SIGABRT},{"BUS",SIGBUS},
	{"FPE",SIGFPE},{"KILL",SIGKILL},{"USR1",SIGUSR1},{"SEGV",SIGSEGV},
	{"USR2",SIGUSR2},{"PIPE",SIGPIPE},{"ALRM",SIGALRM},{"TERM",SIGTERM},
	{"STKFLT",SIGSTKFLT},{"CHLD",SIGCHLD},
	{"CONT",SIGCONT},{"STOP",SIGSTOP},{"TSTP",SIGTSTP},{"TTIN",SIGTTIN},
	{"TTOU",SIGTTOU},{"URG",SIGURG},{"XCPU",SIGXCPU},{"XFSZ",SIGXFSZ},
	{"VTALRM",SIGVTALRM},{"PROF",SIGPROF},{"WINCH",SIGWINCH},{"IO",SIGIO},
	{"PWR",SIGPWR},{"SYS",SIGSYS},{"RTMIN",34},{"RTMAX",64},
};

static int signal_number(const char*name){
	long long number;
	size_t i;
	if(!strncmp(name,"SIG",3))name+=3;
	if(isdigit((unsigned char)*name)&&parse_ll(name,&number)&&number<=64)
		return (int)number;
	for(i=0;i<ARRAY_SIZE(signals);i++)
		if(!strcasecmp(name,signals[i].name))return signals[i].number;
	return -1;
}

static const char*signal_text(int number){
	size_t i;
	for(i=0;i<ARRAY_SIZE(signals);i++)if(signals[i].number==number)return signals[i].name;
	return NULL;
}

static int list_signals(const char*arg){
	long long number;
	const char*name;
	if(arg){
		if(isdigit((unsigned char)*arg)&&parse_ll(arg,&number)){
			if(number>128)number-=128;
			name=signal_text((int)number);
			if(!name){error_msg("unknown signal %s",arg);return 1;}
			puts(name);
			return 0;
		}
		number=signal_number(arg);
		if(number<0){error_msg("unknown signal %s",arg);return 1;}
		printf("%lld\n",number);
		return 0;
	}
	{
		size_t i;
		for(i=1;i<ARRAY_SIZE(signals);i++)printf("%2d) %s\n",signals[i].number,signals[i].name);
	}
	return 0;
}

int kill_main(int argc,char**argv){
	int sig=SIGTERM,i=1,status=0;
	if(i<argc&&!strcmp(argv[i],"-l"))return list_signals(i+1<argc?argv[i+1]:NULL);
	if(i<argc&&!strcmp(argv[i],"-s")){
		if(i+1>=argc){error_msg("option requires an argument -- 's'");return 1;}
		sig=signal_number(argv[i+1]);i+=2;
	}else if(i<argc&&argv[i][0]=='-'&&argv[i][1]&&!option_end(argv[i])){
		sig=signal_number(argv[i]+1);i++;
	}
	if(sig<0){error_msg("unknown signal");return 1;}
	if(i<argc&&option_end(argv[i]))i++;
	if(i==argc){error_msg("not enough arguments");return 1;}
	for(;i<argc;i++){
		long long pid;
		if(!parse_ll(argv[i],&pid)){error_msg("invalid process id '%s'",argv[i]);status=1;continue;}
		if(kill((pid_t)pid,sig)<0){perror_msg(argv[i]);status=1;}
	}
	return status;
}

typedef struct test_parser{
	int argc;
	char**argv;
	int at;
	bool syntax;
}test_parser;

static bool test_unary(const char*op,const char*value,bool*known){
	struct stat st;
	bool exists=lstat(value,&st)==0;
	*known=true;
	if(!strcmp(op,"-n"))return *value!=0;
	if(!strcmp(op,"-z"))return *value==0;
	if(!strcmp(op,"-e"))return stat(value,&st)==0;
	if(!strcmp(op,"-b"))return exists&&S_ISBLK(st.st_mode);
	if(!strcmp(op,"-c"))return exists&&S_ISCHR(st.st_mode);
	if(!strcmp(op,"-d"))return exists&&S_ISDIR(st.st_mode);
	if(!strcmp(op,"-f"))return exists&&S_ISREG(st.st_mode);
	if(!strcmp(op,"-h")||!strcmp(op,"-L"))return exists&&S_ISLNK(st.st_mode);
	if(!strcmp(op,"-p"))return exists&&S_ISFIFO(st.st_mode);
	if(!strcmp(op,"-r"))return exists&&(st.st_mode&0444);
	if(!strcmp(op,"-s"))return exists&&st.st_size>0;
	if(!strcmp(op,"-w"))return exists&&(st.st_mode&0222);
	if(!strcmp(op,"-x"))return exists&&(st.st_mode&0111);
	if(!strcmp(op,"-t")){
		long long fd;
		return parse_ll(value,&fd)&&isatty((int)fd);
	}
	*known=false;
	return false;
}

static bool test_binary(test_parser*p,const char*left,const char*op,const char*right,bool*known){
	long long a,b;
	struct stat sa,sb;
	*known=true;
	if(!strcmp(op,"=")||!strcmp(op,"=="))return !strcmp(left,right);
	if(!strcmp(op,"!="))return strcmp(left,right)!=0;
	if(!strcmp(op,"<"))return strcmp(left,right)<0;
	if(!strcmp(op,">"))return strcmp(left,right)>0;
	if(!strcmp(op,"-ef"))return stat(left,&sa)==0&&stat(right,&sb)==0&&sa.st_dev==sb.st_dev&&sa.st_ino==sb.st_ino;
	if(!strcmp(op,"-nt"))return stat(left,&sa)==0&&(stat(right,&sb)<0||sa.st_mtime>sb.st_mtime);
	if(!strcmp(op,"-ot"))return stat(right,&sb)==0&&(stat(left,&sa)<0||sa.st_mtime<sb.st_mtime);
	if(!strcmp(op,"-eq")||!strcmp(op,"-ne")||!strcmp(op,"-lt")||
	   !strcmp(op,"-le")||!strcmp(op,"-gt")||!strcmp(op,"-ge")){
		if(!parse_ll(left,&a)||!parse_ll(right,&b)){p->syntax=true;return false;}
		if(!strcmp(op,"-eq"))return a==b;
		if(!strcmp(op,"-ne"))return a!=b;
		if(!strcmp(op,"-lt"))return a<b;
		if(!strcmp(op,"-le"))return a<=b;
		if(!strcmp(op,"-gt"))return a>b;
		return a>=b;
	}
	*known=false;
	return false;
}

static bool test_or(test_parser*p);

static bool test_primary(test_parser*p){
	const char*first;
	bool known,value;
	if(p->at>=p->argc){p->syntax=true;return false;}
	first=p->argv[p->at++];
	if(!strcmp(first,"(")){
		value=test_or(p);
		if(p->at>=p->argc||strcmp(p->argv[p->at++],")"))p->syntax=true;
		return value;
	}
	if(p->at<p->argc){
		value=test_unary(first,p->argv[p->at],&known);
		if(known){p->at++;return value;}
	}
	if(p->at+1<p->argc){
		value=test_binary(p,first,p->argv[p->at],p->argv[p->at+1],&known);
		if(known){p->at+=2;return value;}
	}
	return *first!=0;
}

static bool test_not(test_parser*p){
	if(p->at<p->argc&&!strcmp(p->argv[p->at],"!")){
		p->at++;
		return !test_not(p);
	}
	return test_primary(p);
}

static bool test_and(test_parser*p){
	bool value=test_not(p);
	while(p->at<p->argc&&!strcmp(p->argv[p->at],"-a")){
		p->at++;
		value=test_not(p)&&value;
	}
	return value;
}

static bool test_or(test_parser*p){
	bool value=test_and(p);
	while(p->at<p->argc&&!strcmp(p->argv[p->at],"-o")){
		p->at++;
		value=test_and(p)||value;
	}
	return value;
}

int test_main(int argc,char**argv){
	test_parser parser;
	bool value;
	int count=argc-1;
	if(argc==2&&!strcmp(argv[1],"--help"))
		return toolbox_print_help(applet_name)<0?2:0;
	if(!strcmp(base_name(argv[0]),"[")){
		if(count<1||strcmp(argv[argc-1],"]")){error_msg("missing ]");return 2;}
		count--;
	}
	if(count==0)return 1;
	if(count==1)return argv[1][0]?0:1;
	parser=(test_parser){.argc=count+1,.argv=argv,.at=1};
	value=test_or(&parser);
	if(parser.syntax||parser.at!=parser.argc){error_msg("syntax error");return 2;}
	return value?0:1;
}

struct task_info{
	int64_t pid,ppid,pgid,sid;
	int32_t state,reserved;
	char name[32];
};

static char task_state(int state){
	if(state==5)return 'T';
	if(state==1)return 'D';
	if(state==2)return 'S';
	if(state>=6)return 'Z';
	return 'R';
}

int ps_main(int argc,char**argv){
	struct task_info*tasks;
	intn_t count;
	size_t i;
	bool full=false;
	if(argc>1){
		if(argc==2&&(!strcmp(argv[1],"-f")||!strcmp(argv[1],"-ef")))full=true;
		else if(strcmp(argv[1],"w")&&strcmp(argv[1],"-w")){error_msg("unsupported option '%s'",argv[1]);return 1;}
	}
	if(!(tasks=malloc(128*sizeof(*tasks)))){perror_msg(NULL);return 1;}
	count=syscall(65537,(uintn_t)tasks,128);
	if(count<0){free(tasks);error_msg("cannot read process table");return 1;}
	if(full)puts("  PID  PPID USER     STAT COMMAND");
	else puts("  PID USER       TIME COMMAND");
	for(i=0;i<(size_t)count;i++){
		if(full)printf("%5lld %5lld root       %c %s\n",tasks[i].pid,tasks[i].ppid,task_state(tasks[i].state),tasks[i].name);
		else printf("%5lld root       0:00 %s\n",tasks[i].pid,tasks[i].name);
	}
	free(tasks);
	return 0;
}

/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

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
	if(!strncasecmp(name,"SIG",3))name+=3;
	if(isdigit((unsigned char)*name)&&parse_ll(name,&number)&&number>=0&&number<=64)
		return (int)number;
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
	if(!strcasecmp(name,"IOT"))return SIGABRT;
	if(!strcasecmp(name,"CLD"))return SIGCHLD;
	if(!strcasecmp(name,"POLL"))return SIGIO;
	for(i=0;i<ARRAY_SIZE(signals);i++)
		if(!strcasecmp(name,signals[i].name))return signals[i].number;
	return -1;
}

static const char*signal_text(int number,char*buffer,size_t size){
	size_t i;
	for(i=0;i<ARRAY_SIZE(signals);i++)if(signals[i].number==number)return signals[i].name;
	if(number>34&&number<64){
		if(snprintf(buffer,size,"RTMIN+%d",number-34)<0)return NULL;
		return buffer;
	}
	return NULL;
}

static int kill_output(const char*format,...) cdecl_attr_printf(1,2);

static int kill_output(const char*format,...){
	va_list va;
	char*line;
	int length,status;
	va_start(va,format);
	length=(int)vasprintf(&line,format,va);
	va_end(va);
	if(length<0){perror_msg(NULL);return -1;}
	status=full_write(1,line,(size_t)length);
	if(status<0)perror_msg("standard output");
	free(line);
	return status;
}

static int list_signals(const char*arg,bool table){
	long long number;
	unsigned long long mask;
	const char*name;
	char text[32];
	int column=0;
	if(arg){
		if(!strncasecmp(arg,"0x",2)&&parse_ull(arg,&mask,0)){
			for(int sig=1;sig<=64;sig++)if(mask&(1ULL<<(sig-1))){
				name=signal_text(sig,text,sizeof(text));
				if(name&&kill_output("%s\n",name)<0)return 1;
			}
			return 0;
		}
		if(isdigit((unsigned char)*arg)&&parse_ll(arg,&number)){
			if(number>=128)number-=128;
			if(number==0)return kill_output("0\n")<0?1:0;
			name=signal_text((int)number,text,sizeof(text));
			if(!name){error_msg("unknown signal %s",arg);return 1;}
			return kill_output("%s\n",name)<0?1:0;
		}
		number=signal_number(arg);
		if(number<0){error_msg("unknown signal %s",arg);return 1;}
		return kill_output("%lld\n",number)<0?1:0;
	}
	for(int sig=1;sig<=64;sig++){
		name=signal_text(sig,text,sizeof(text));
		if(!name)continue;
		if(table){
			if(kill_output("%2d) %-10s%s",sig,name,++column%4?"":"\n")<0)return 1;
		}else if(kill_output("%s%s",name,sig==64?"\n":" ")<0)return 1;
	}
	if(table&&column%4&&kill_output("\n")<0)return 1;
	return 0;
}

static char**prepare_kill_argv(int argc,char**argv,int*out_count){
	char**prepared;
	int count=1;
	bool parsing=true;
	if(!(prepared=calloc((size_t)argc*2+1,sizeof(*prepared))))return NULL;
	prepared[0]=argv[0];
	for(int i=1;i<argc;i++){
		const char*arg=argv[i];
		if(parsing&&option_end(arg))parsing=false;
		if(parsing&&arg[0]=='-'&&arg[1]&&arg[1]!='-'&&
		   strcmp(arg,"-l")&&strcmp(arg,"-L")&&strcmp(arg,"-p")&&
		   strcmp(arg,"-s")&&signal_number(arg+1)>=0){
			prepared[count++]="-s";
			prepared[count++]=argv[i]+1;
		}else prepared[count++]=argv[i];
	}
	*out_count=count;
	return prepared;
}

int kill_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,'h'},
		{"list",optional_argument,NULL,'l'},
		{"pid",no_argument,NULL,'p'},
		{"signal",required_argument,NULL,'s'},
		{"table",no_argument,NULL,'L'},
		{"verbose",no_argument,NULL,1},
		{NULL,0,NULL,0},
	};
	int argument_count;
	char**arguments=prepare_kill_argv(argc,argv,&argument_count);
	const char*list_arg=NULL;
	bool list=false,table=false,pids=false,verbose=false;
	int sig=SIGTERM,status=0,option;
	if(!arguments){perror_msg(NULL);return 1;}
	optind=0;
	while((option=getopt_long(
		argument_count,arguments,"hl::Lps:",long_options,NULL
	))!=-1)
		switch(option){
			case'h':free(arguments);return toolbox_print_help("kill")<0?1:0;
			case'l':list=true;list_arg=optarg;break;
			case'L':table=true;break;
			case'p':pids=true;break;
			case's':
				sig=signal_number(optarg);
				if(sig<0){error_msg("unknown signal %s",optarg);free(arguments);return 1;}
				break;
			case 1:verbose=true;break;
			default:free(arguments);return 1;
		}
	if(list||table){
		if(list&&table){error_msg("options '-lL' are incompatible");free(arguments);return 1;}
		if(pids||verbose){error_msg("incompatible options");free(arguments);return 1;}
		if(!list_arg&&list&&optind<argument_count)list_arg=arguments[optind++];
		if(optind<argument_count){error_msg("too many arguments");free(arguments);return 1;}
		status=list_signals(list_arg,table);
		free(arguments);
		return status;
	}
	if(optind==argument_count){error_msg("not enough arguments");free(arguments);return 1;}
	for(;optind<argument_count;optind++){
		long long pid;
		if(!parse_ll(arguments[optind],&pid)){
			error_msg("invalid process id '%s'",arguments[optind]);status=1;continue;
		}
		if(pids){
			if(kill_output("%lld\n",pid)<0)status=1;
			continue;
		}
		if(kill((pid_t)pid,sig)<0){perror_msg(arguments[optind]);status=1;continue;}
		if(verbose&&kill_output("sending signal %d to pid %lld\n",sig,pid)<0)status=1;
	}
	free(arguments);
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
	bool exists=stat(value,&st)==0;
	*known=true;
	if(!strcmp(op,"-n"))return *value!=0;
	if(!strcmp(op,"-z"))return *value==0;
	if(!strcmp(op,"-e"))return exists;
	if(!strcmp(op,"-b"))return exists&&S_ISBLK(st.st_mode);
	if(!strcmp(op,"-c"))return exists&&S_ISCHR(st.st_mode);
	if(!strcmp(op,"-d"))return exists&&S_ISDIR(st.st_mode);
	if(!strcmp(op,"-f"))return exists&&S_ISREG(st.st_mode);
	if(!strcmp(op,"-h")||!strcmp(op,"-L")){
		exists=lstat(value,&st)==0;
		return exists&&S_ISLNK(st.st_mode);
	}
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
		return toolbox_print_help(applet_name)<0?1:0;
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
	int32_t state,flags;
	char name[32];
};

// a thread of the kernel's own, which ps shows in brackets as Linux's does
#define TASK_INFO_KERNEL 0x1

static char task_state(int state){
	if(state==5)return 'T';
	if(state==1)return 'D';
	if(state==2)return 'S';
	if(state>=6)return 'Z';
	return 'R';
}

typedef enum ps_field{
	PS_PID,PS_PPID,PS_PGID,PS_SID,PS_STAT,PS_COMM,
}ps_field;

typedef struct ps_options{
	int64_t pids[128],ppids[128],pgids[128],sids[128];
	size_t pid_count,ppid_count,pgid_count,sid_count;
	const char*names[32];
	size_t name_count;
	ps_field fields[16],sort_field;
	size_t field_count;
	bool headers,reverse_sort,sort_set,full,jobs;
}ps_options;

static int ps_id_list(const char*text,int64_t*values,size_t*count){
	const char*p=text;
	if(!text||!*text)return -1;
	while(*p){
		char*end;
		long long value;
		if(*count>=128)return -1;
		errno=0;
		value=strtoll(p,&end,10);
		if(errno||end==p||value<0||(*end&&*end!=','))return -1;
		values[(*count)++]=value;
		if(!*end)return 0;
		p=end+1;
		if(!*p)return -1;
	}
	return 0;
}

static bool ps_name_match(const char*name,const char*list){
	const char*p=list;
	size_t length=strlen(name);
	while(*p){
		const char*end=strchrnul(p,',');
		if((size_t)(end-p)==length&&!memcmp(p,name,length))return true;
		if(!*end)break;
		p=end+1;
	}
	return false;
}

static bool ps_id_match(int64_t value,const int64_t*list,size_t count){
	for(size_t at=0;at<count;at++)if(list[at]==value)return true;
	return false;
}

static bool ps_selected(const struct task_info*task,const ps_options*options){
	bool any=options->pid_count||options->ppid_count||options->pgid_count||
		options->sid_count||options->name_count;
	if(!any)return true;
	if(ps_id_match(task->pid,options->pids,options->pid_count)||
	   ps_id_match(task->ppid,options->ppids,options->ppid_count)||
	   ps_id_match(task->pgid,options->pgids,options->pgid_count)||
	   ps_id_match(task->sid,options->sids,options->sid_count))return true;
	for(size_t at=0;at<options->name_count;at++)
		if(ps_name_match(task->name,options->names[at]))return true;
	return false;
}

static bool ps_field_name(const char*text,size_t length,ps_field*out){
	static const struct ps_field_name{const char*name;ps_field field;}names[]={
		{"pid",PS_PID},{"ppid",PS_PPID},{"pgid",PS_PGID},{"sid",PS_SID},
		{"stat",PS_STAT},{"state",PS_STAT},{"comm",PS_COMM},{"command",PS_COMM},
	};
	for(size_t at=0;at<ARRAY_SIZE(names);at++)
		if(strlen(names[at].name)==length&&!strncasecmp(text,names[at].name,length)){
			*out=names[at].field;return true;
		}
	return false;
}

static int ps_add_fields(const char*text,ps_options*options){
	const char*p=text;
	while(*p){
		const char*end=p;
		ps_field field;
		while(*end&&*end!=','&&!isspace((unsigned char)*end))end++;
		if(end==p||options->field_count>=ARRAY_SIZE(options->fields)||
		   !ps_field_name(p,(size_t)(end-p),&field))return -1;
		options->fields[options->field_count++]=field;
		while(*end&&(*end==','||isspace((unsigned char)*end)))end++;
		p=end;
	}
	return 0;
}

static int ps_sort_key(const char*text,ps_options*options){
	size_t length;
	if(*text=='+'||*text=='-'){
		options->reverse_sort=*text=='-';text++;
	}
	length=strcspn(text,",");
	if(!length||text[length]||!ps_field_name(text,length,&options->sort_field))return -1;
	options->sort_set=true;
	return 0;
}

static int ps_task_compare(
	const struct task_info*a,const struct task_info*b,const ps_options*options
){
	int result=0;
	ps_field field=options->sort_set?options->sort_field:PS_PID;
	if(field==PS_COMM)result=strcmp(a->name,b->name);
	else{
		int64_t left=field==PS_PID?a->pid:field==PS_PPID?a->ppid:
			field==PS_PGID?a->pgid:field==PS_SID?a->sid:
			task_state(a->state);
		int64_t right=field==PS_PID?b->pid:field==PS_PPID?b->ppid:
			field==PS_PGID?b->pgid:field==PS_SID?b->sid:
			task_state(b->state);
		result=left<right?-1:left>right?1:0;
	}
	return options->reverse_sort?-result:result;
}

static void ps_sort_tasks(
	struct task_info*tasks,size_t count,const ps_options*options
){
	for(size_t at=0;at<count;at++){
		size_t best=at;
		for(size_t scan=at+1;scan<count;scan++)
			if(ps_task_compare(&tasks[scan],&tasks[best],options)<0)best=scan;
		if(best!=at){
			struct task_info swap=tasks[at];tasks[at]=tasks[best];tasks[best]=swap;
		}
	}
}

static const char*ps_header(ps_field field){
	static const char*const names[]={"PID","PPID","PGID","SID","STAT","COMMAND"};
	return names[field];
}

static int ps_print_field(const struct task_info*task,ps_field field,bool first){
	if(!first&&putchar(' ')<0)return -1;
	switch(field){
		case PS_PID:return printf("%5lld",task->pid)<0?-1:0;
		case PS_PPID:return printf("%5lld",task->ppid)<0?-1:0;
		case PS_PGID:return printf("%5lld",task->pgid)<0?-1:0;
		case PS_SID:return printf("%5lld",task->sid)<0?-1:0;
		case PS_STAT:return putchar(task_state(task->state))<0?-1:0;
		case PS_COMM:
			return printf((task->flags&TASK_INFO_KERNEL)?"[%s]":"%s",task->name)<0?-1:0;
	}
	return -1;
}

int ps_main(int argc,char**argv){
	static const struct option long_options[]={
		{"Group",required_argument,NULL,'g'},
		{"command",required_argument,NULL,'C'},
		{"format",required_argument,NULL,'o'},
		{"full",no_argument,NULL,'f'},
		{"group",required_argument,NULL,'g'},
		{"help",no_argument,NULL,1},
		{"no-headers",no_argument,NULL,2},
		{"pid",required_argument,NULL,'p'},
		{"ppid",required_argument,NULL,3},
		{"sid",required_argument,NULL,'s'},
		{"sort",required_argument,NULL,4},
		{NULL,0,NULL,0},
	};
	struct task_info*tasks=NULL;
	static ps_options options;
	intn_t count;
	int option;
	memset(&options,0,sizeof(options));
	options.headers=true;
	optind=0;
	while((option=getopt_long(argc,argv,"AC:efg:jo:p:s:",long_options,NULL))!=-1)
		switch(option){
			case 'A':case 'e':break;
			case 'C':
				if(options.name_count>=ARRAY_SIZE(options.names))return 1;
				options.names[options.name_count++]=optarg;break;
			case 'f':options.full=true;break;
			case 'j':options.jobs=true;break;
			case 'g':
				if(ps_id_list(optarg,options.pgids,&options.pgid_count)<0)goto bad_list;
				break;
			case 'o':
				if(ps_add_fields(optarg,&options)<0){
					error_msg("unknown output format '%s'",optarg);return 1;
				}
				break;
			case 'p':
				if(ps_id_list(optarg,options.pids,&options.pid_count)<0)goto bad_list;
				break;
			case 's':
				if(ps_id_list(optarg,options.sids,&options.sid_count)<0)goto bad_list;
				break;
			case 1:return toolbox_print_help("ps")<0?1:0;
			case 2:options.headers=false;break;
			case 3:
				if(ps_id_list(optarg,options.ppids,&options.ppid_count)<0)goto bad_list;
				break;
			case 4:
				if(ps_sort_key(optarg,&options)<0){
					error_msg("unknown sort key '%s'",optarg);return 1;
				}
				break;
			default:return 1;
		}
	if(optind<argc){error_msg("extra operand '%s'",argv[optind]);return 1;}
	if(!options.field_count){
		if(options.full){
			options.fields[options.field_count++]=PS_PID;
			options.fields[options.field_count++]=PS_PPID;
		}else if(options.jobs){
			options.fields[options.field_count++]=PS_PID;
			options.fields[options.field_count++]=PS_PGID;
			options.fields[options.field_count++]=PS_SID;
		}else options.fields[options.field_count++]=PS_PID;
		options.fields[options.field_count++]=PS_STAT;
		options.fields[options.field_count++]=PS_COMM;
	}
	// as many as there are: a table filled to the last is read again twice as large
	for(size_t capacity=128;;capacity*=2){
		struct task_info*more=realloc(tasks,capacity*sizeof(*tasks));
		if(!more){free(tasks);perror_msg(NULL);return 1;}
		tasks=more;
		count=syscall(65537,(uintn_t)tasks,capacity);
		if(count<0||(size_t)count<capacity)break;
	}
	if(count<0){free(tasks);error_msg("cannot read process table");return 1;}
	ps_sort_tasks(tasks,(size_t)count,&options);
	if(options.headers)for(size_t field=0;field<options.field_count;field++){
		if(field&&putchar(' ')<0)goto output_error;
		if(printf("%s",ps_header(options.fields[field]))<0)goto output_error;
		if(field+1==options.field_count&&putchar('\n')<0)goto output_error;
	}
	for(size_t at=0;at<(size_t)count;at++)if(ps_selected(&tasks[at],&options)){
		for(size_t field=0;field<options.field_count;field++)
			if(ps_print_field(&tasks[at],options.fields[field],field==0)<0)goto output_error;
		if(putchar('\n')<0)goto output_error;
	}
	free(tasks);
	return 0;
	bad_list:
	error_msg("invalid process list '%s'",optarg);
	return 1;
	output_error:
	perror_msg("standard output");free(tasks);return 1;
}

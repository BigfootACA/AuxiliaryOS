/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>
#include<regex.h>

typedef struct proc_task{
	int64_t pid,ppid,pgid,sid;
	int32_t state,reserved;
	char name[32];
}proc_task;

static int proc_tasks(proc_task**out){
	size_t capacity=1024;
	proc_task*tasks=malloc(capacity*sizeof(*tasks));
	intn_t count;
	if(!tasks)return -1;
	count=syscall(65537,(uintn_t)tasks,capacity);
	if(count<0){free(tasks);errno=EIO;return -1;}
	*out=tasks;return (int)count;
}

static uint64_t meminfo_value(const char*text,const char*name){
	size_t length=strlen(name);
	for(const char*line=text;*line;){
		const char*end=strchrnul(line,'\n');
		if((size_t)(end-line)>length&&!memcmp(line,name,length)&&line[length]==':'){
			const char*value=line+length+1;
			while(value<end&&isspace((unsigned char)*value))value++;
			return strtoull(value,NULL,10)*1024;
		}
		line=*end?end+1:end;
	}
	return 0;
}

static void free_format(uint64_t value,uint64_t unit,bool human,char out[32]){
	if(!human){snprintf(out,32,"%llu",(unsigned long long)(value/unit));return;}
	{
		static const char units[]="BKMGTPE";
		unsigned power=0;
		uint64_t whole=value,tenth=0;
		while(whole>=unit&&power+1<sizeof(units)-1){tenth=whole%unit*10/unit;whole/=unit;power++;}
		if(power&&whole<10&&tenth)snprintf(out,32,"%llu.%llu%c",
		   (unsigned long long)whole,(unsigned long long)tenth,units[power]);
		else snprintf(out,32,"%llu%c",(unsigned long long)whole,units[power]);
	}
}

static int free_once(uint64_t unit,bool human,bool wide,bool total_line,bool line_mode){
	char*text=read_all("/proc/meminfo",NULL);
	uint64_t total,free_value,available,buffers,cached,used;
	char values[8][32];
	if(!text){perror_msg("/proc/meminfo");return 1;}
	total=meminfo_value(text,"MemTotal"),free_value=meminfo_value(text,"MemFree");
	available=meminfo_value(text,"MemAvailable"),buffers=meminfo_value(text,"Buffers");
	cached=meminfo_value(text,"Cached"),used=total>free_value+buffers+cached?
		total-free_value-buffers-cached:total-free_value;
	free(text);
	free_format(total,unit,human,values[0]);free_format(used,unit,human,values[1]);
	free_format(free_value,unit,human,values[2]);free_format(buffers,unit,human,values[3]);
	free_format(cached,unit,human,values[4]);free_format(available,unit,human,values[5]);
	free_format(0,unit,human,values[6]);
	if(line_mode){
		printf("Mem: %s %s %s %s %s %s Swap: %s %s %s\n",values[0],values[1],values[2],
		   values[3],values[4],values[5],values[6],values[6],values[6]);
	}else{
		if(wide)puts("               total        used        free      shared     buffers       cache   available");
		else puts("               total        used        free      shared  buff/cache   available");
		if(wide)printf("Mem:     %11s %11s %11s %11s %11s %11s %11s\n",
		   values[0],values[1],values[2],values[6],values[3],values[4],values[5]);
		else printf("Mem:     %11s %11s %11s %11s %11s %11s\n",
		   values[0],values[1],values[2],values[6],values[4],values[5]);
		printf("Swap:    %11s %11s %11s\n",values[6],values[6],values[6]);
		if(total_line)printf("Total:   %11s %11s %11s\n",values[0],values[1],values[2]);
	}
	return 0;
}

int free_main(int argc,char**argv){
	static const struct option long_options[]={
		{"bytes",no_argument,NULL,'b'},
		{"count",required_argument,NULL,'c'},
		{"gibi",no_argument,NULL,'g'},
		{"help",no_argument,NULL,1},
		{"human",no_argument,NULL,'h'},
		{"kibi",no_argument,NULL,'k'},
		{"line",no_argument,NULL,'L'},
		{"mebi",no_argument,NULL,'m'},
		{"seconds",required_argument,NULL,'s'},
		{"si",no_argument,NULL,2},
		{"total",no_argument,NULL,'t'},
		{"wide",no_argument,NULL,'w'},
		{NULL,0,NULL,0},
	};
	uint64_t unit=1024;
	double interval=0.0;
	unsigned count=1;
	bool human=false,wide=false,total=false,line=false,si=false;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"bc:ghkLms:tw",long_options,NULL))!=-1)switch(option){
		case 'b':unit=1;break;
		case 'c':count=(unsigned)strtoul(optarg,NULL,10);if(!count)return 1;break;
		case 'g':unit=UINT64_C(1024)*1024*1024;break;
		case 'h':human=true;break;
		case 'k':unit=1024;break;
		case 'L':line=true;break;
		case 'm':unit=1024*1024;break;
		case 's':{const char*end;if(!parse_decimal(optarg,&end,&interval)||*end||interval<0)return 1;count=UINT_MAX;break;}
		case 't':total=true;break;
		case 'w':wide=true;break;
		case 1:return toolbox_print_help("free")<0?1:0;
		case 2:si=true;if(human)unit=1000;break;
		default:return 1;
	}
	if(optind<argc){error_msg("unexpected argument '%s'",argv[optind]);return 1;}
	if(si&&human)unit=1000;
	for(unsigned iteration=0;iteration<count;iteration++){
		if(iteration&&putchar('\n')<0)return 1;
		if(free_once(unit,human,wide,total,line))return 1;
		if(iteration+1<count&&interval>0)usleep((unsigned)MIN(interval*1000000.0,4294967295.0));
		else if(iteration+1<count&&!interval)break;
	}
	return 0;
}

typedef struct pid_filter{
	pid_t values[128];
	size_t count;
}pid_filter;

static bool parse_pid_filter(const char*text,pid_filter*filter){
	char*copy=strdup(text),*save=NULL,*item;
	if(!copy)return false;
	for(item=strtok_r(copy,",",&save);item;item=strtok_r(NULL,",",&save)){
		long value=strtol(item,NULL,10);
		if(value<0||filter->count>=ARRAY_SIZE(filter->values)){free(copy);return false;}
		filter->values[filter->count++]=(pid_t)value;
	}
	free(copy);return true;
}

static bool filter_contains(const pid_filter*filter,pid_t value){
	if(!filter->count)return true;
	for(size_t i=0;i<filter->count;i++)if(filter->values[i]==value)return true;
	return false;
}

typedef struct pgrep_options{
	bool full,ignore_case,inverse,exact,list_name,list_full,count,quiet,newest,oldest,echo;
	const char*delimiter;
	pid_filter pids,parents,pgroups,sessions;
	int signal;
}pgrep_options;

static int pgrep_signal(const char*text){
	static const struct{const char*name;int number;}signals[]={
		{"HUP",SIGHUP},{"INT",SIGINT},{"QUIT",SIGQUIT},{"KILL",SIGKILL},
		{"TERM",SIGTERM},{"USR1",SIGUSR1},{"USR2",SIGUSR2},{"STOP",SIGSTOP},
		{"CONT",SIGCONT},{"CHLD",SIGCHLD},{"SEGV",SIGSEGV},
	};
	long number;
	if(!strncasecmp(text,"SIG",3))text+=3;
	number=strtol(text,NULL,10);if(number>0&&number<=64)return (int)number;
	for(size_t i=0;i<ARRAY_SIZE(signals);i++)if(!strcasecmp(text,signals[i].name))return signals[i].number;
	return -1;
}

static char*task_cmdline(pid_t pid){
	char path[64],*text;
	size_t length;
	snprintf(path,sizeof(path),"/proc/%lld/cmdline",(long long)pid);
	if(!(text=read_all(path,&length)))return NULL;
	for(size_t i=0;i<length;i++)if(!text[i])text[i]=' ';
	while(length&&text[length-1]==' ')text[--length]=0;
	return text;
}

static bool pgrep_task_match(const proc_task*task,const pgrep_options*options,regex_t*regex){
	char*cmdline=NULL;
	const char*value=task->name;
	bool matched;
	if((pid_t)task->pid==getpid()||!filter_contains(&options->pids,(pid_t)task->pid)||
	   !filter_contains(&options->parents,(pid_t)task->ppid)||
	   !filter_contains(&options->pgroups,(pid_t)task->pgid)||
	   !filter_contains(&options->sessions,(pid_t)task->sid))return false;
	if(options->full){cmdline=task_cmdline((pid_t)task->pid);if(cmdline)value=cmdline;}
	matched=regexec(regex,value,0,NULL,0)==0;
	if(options->exact&&matched){
		regmatch_t match;
		matched=regexec(regex,value,1,&match,0)==0&&match.rm_so==0&&match.rm_eo==(int)strlen(value);
	}
	free(cmdline);
	return options->inverse?!matched:matched;
}

static int pgrep_parse(int argc,char**argv,pgrep_options*options,bool killing,int*pattern){
	static const struct option long_options[]={
		{"count",no_argument,NULL,'c'},
		{"delimiter",required_argument,NULL,'d'},
		{"echo",no_argument,NULL,'e'},
		{"exact",no_argument,NULL,'x'},
		{"full",no_argument,NULL,'f'},
		{"help",no_argument,NULL,'h'},
		{"ignore-case",no_argument,NULL,'i'},
		{"inverse",no_argument,NULL,'v'},
		{"list-full",no_argument,NULL,'a'},
		{"list-name",no_argument,NULL,'l'},
		{"newest",no_argument,NULL,'n'},
		{"oldest",no_argument,NULL,'o'},
		{"parent",required_argument,NULL,'P'},
		{"pgroup",required_argument,NULL,'g'},
		{"pid",required_argument,NULL,'p'},
		{"quiet",no_argument,NULL,'q'},
		{"session",required_argument,NULL,'s'},
		{"signal",required_argument,NULL,'S'},
		{NULL,0,NULL,0},
	};
	int option;
	options->delimiter="\n",options->signal=SIGTERM;
	optind=0;
	while((option=getopt_long(argc,argv,"acd:efg:hilnop:P:qs:S:vx",long_options,NULL))!=-1)switch(option){
		case 'a':options->list_full=true;break;case 'c':options->count=true;break;
		case 'd':options->delimiter=optarg;break;case 'e':options->echo=true;break;
		case 'f':options->full=true;break;
		case 'g':if(!parse_pid_filter(optarg,&options->pgroups))return -1;break;
		case 'h':return toolbox_print_help(killing?"pkill":"pgrep")<0?-1:1;
		case 'i':options->ignore_case=true;break;case 'l':options->list_name=true;break;
		case 'n':options->newest=true;break;case 'o':options->oldest=true;break;
		case 'p':if(!parse_pid_filter(optarg,&options->pids))return -1;break;
		case 'P':if(!parse_pid_filter(optarg,&options->parents))return -1;break;
		case 'q':options->quiet=true;break;
		case 's':if(!parse_pid_filter(optarg,&options->sessions))return -1;break;
		case 'S':options->signal=pgrep_signal(optarg);if(options->signal<0)return -1;break;
		case 'v':options->inverse=true;break;case 'x':options->exact=true;break;
		default:return -1;
	}
	if(killing&&optind<argc&&argv[optind][0]=='-'&&argv[optind][1]){
		int signal=pgrep_signal(argv[optind]+1);if(signal>0)options->signal=signal,optind++;
	}
	if(argc-optind!=1){error_msg("missing search pattern");return -1;}
	*pattern=optind;return 0;
}

static int pgrep_run(int argc,char**argv,bool killing){
	pgrep_options*options=calloc(1,sizeof(*options));
	proc_task*tasks=NULL;
	regex_t*regex=malloc(sizeof(*regex));
	int pattern,parsed,count,status=1,flags=REG_EXTENDED;
	if(!options||!regex){free(options),free(regex);perror_msg(NULL);return 2;}
	parsed=pgrep_parse(argc,argv,options,killing,&pattern);
	if(parsed){free(options),free(regex);return parsed>0?0:2;}
	if(options->ignore_case)flags|=REG_ICASE;
	if(regcomp(regex,argv[pattern],flags)!=0){
		error_msg("invalid regular expression");free(options),free(regex);return 2;
	}
	if((count=proc_tasks(&tasks))<0){
		perror_msg(NULL);regfree(regex);free(options),free(regex);return 2;
	}
	{
		ssize_t selected=-1;unsigned matches=0;
		for(int i=0;i<count;i++)if(pgrep_task_match(&tasks[i],options,regex)){
			if(options->newest&&(selected<0||tasks[i].pid>tasks[selected].pid)){selected=i;continue;}
			if(options->oldest&&(selected<0||tasks[i].pid<tasks[selected].pid)){selected=i;continue;}
			if(options->newest||options->oldest)continue;
			matches++;
			if(killing){
				if(kill((pid_t)tasks[i].pid,options->signal)<0)continue;
				if(options->echo)printf("%s killed (pid %lld)\n",tasks[i].name,(long long)tasks[i].pid);
			}else if(!options->quiet&&!options->count){
				char*cmdline=options->list_full?task_cmdline((pid_t)tasks[i].pid):NULL;
				if(options->list_name||options->list_full)printf("%lld %s%s",(long long)tasks[i].pid,
				   cmdline?:tasks[i].name,options->delimiter);
				else printf("%lld%s",(long long)tasks[i].pid,options->delimiter);
				free(cmdline);
			}
		}
		if(selected>=0){
			matches=1;
			if(killing){if(kill((pid_t)tasks[selected].pid,options->signal)<0)matches=0;
				else if(options->echo)printf("%s killed (pid %lld)\n",tasks[selected].name,(long long)tasks[selected].pid);}
			else if(!options->quiet&&!options->count)printf("%lld%s",(long long)tasks[selected].pid,options->delimiter);
		}
		if(options->count&&!options->quiet)printf("%u\n",matches);
		if(matches)status=0;
	}
	free(tasks),regfree(regex);free(regex),free(options);return status;
}

int pgrep_main(int argc,char**argv){return pgrep_run(argc,argv,false);}
int pkill_main(int argc,char**argv){return pgrep_run(argc,argv,true);}

int prtstat_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,'h'},
		{"raw",no_argument,NULL,'r'},
		{NULL,0,NULL,0},
	};
	bool raw=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"hr",long_options,NULL))!=-1)switch(option){
		case 'h':return toolbox_print_help("prtstat")<0?1:0;
		case 'r':raw=true;break;default:return 1;
	}
	if(optind==argc){error_msg("missing pid");return 1;}
	for(;optind<argc;optind++){
		char path[64],*text;
		snprintf(path,sizeof(path),"/proc/%s/status",argv[optind]);
		if(!(text=read_all(path,NULL))){perror_msg(path);status=1;continue;}
		if(raw)printf("%s",text);
		else{
			char*name=strstr(text,"Name:\t"),*state=strstr(text,"State:\t"),*ppid=strstr(text,"PPid:\t");
			printf("Process: %s\n",argv[optind]);
			if(name)printf("  Name: %.31s\n",name+6);
			if(state)printf("  State: %.31s\n",state+7);
			if(ppid)printf("  Parent PID: %ld\n",strtol(ppid+6,NULL,10));
		}
		free(text);
	}
	return status;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"logcat.h"
#include<errno.h>
#include<getopt.h>
#include<regex.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

static struct filter{const char*tag;int level;}*filters;
static unsigned nfilters,buffers=3;
static int default_level=AUX_LOG_VERBOSE;
static const char*format="threadtime";
static bool use_regex,changed=true,failed;
static regex_t expression;
static FILE*output;
static aux_log_record*tail;
static size_t ntail,tail_at,tail_count;
static uint64_t since;

static void on_change(int bus,int sub,const ipcbus_message*m,void*opaque){
	(void)bus;(void)sub;(void)opaque;
	if(m->type==IPCBUS_MSG_EVENT||m->type==IPCBUS_MSG_LOST||m->type==IPCBUS_MSG_UP)changed=true;
}

static void print_record(const aux_log_record*r){
	char*line=malloc(8192);
	if(!line){failed=true;return;}
	int n=logcat_format(r,format,line,8192);
	if(n<0||n>=8192||fwrite(line,1,n,output)!=(size_t)n)failed=true;
	free(line);
}

static void collect(const aux_log_record*r,void*opaque){
	(void)opaque;
	unsigned buffer=!strcmp(r->buffer,"kernel")?4:!strcmp(r->buffer,"system")?2:1;
	int level=default_level;
	for(unsigned i=0;i<nfilters;i++)if(!strcmp(filters[i].tag,r->tag))level=filters[i].level;
	if(!(buffers&buffer)||r->level>level||r->realtime<since||
		(use_regex&&regexec(&expression,r->message,0,NULL,0)))return;
	if(tail){
		tail[tail_at]=*r,tail_at=(tail_at+1)%ntail;
		if(tail_count<ntail)tail_count++;
	}else print_record(r);
}

static bool count(const char*s,unsigned long long*out){
	char*end;
	if(!*s||strspn(s,"0123456789")!=strlen(s))return false;
	errno=0;
	*out=strtoull(s,&end,10);
	return !errno&&!*end;
}

static bool start_time(const char*s){
	struct tm tm;
	time_t now=time(NULL);
	localtime_r(&now,&tm);
	int used=0,month;
	if(sscanf(s,"%2d-%2d %2d:%2d:%2d%n",&month,&tm.tm_mday,&tm.tm_hour,&tm.tm_min,&tm.tm_sec,&used)!=5||
		used!=14||month<1||month>12||tm.tm_mday<1||tm.tm_mday>31||tm.tm_hour<0||tm.tm_hour>23||
		tm.tm_min<0||tm.tm_min>59||tm.tm_sec<0||tm.tm_sec>59)return false;
	tm.tm_mon=month-1;
	tm.tm_isdst=-1;
	unsigned micros=0,scale=100000;
	s+=used;
	if(*s=='.'){
		s++;
		if(*s<'0'||*s>'9')return false;
		while(*s>='0'&&*s<='9'){micros+=(*s++-'0')*scale;scale/=10;}
	}
	if(*s)return false;
	since=(uint64_t)mktime(&tm)*1000000+micros;
	return true;
}

int logcat_main(int argc,char**argv){
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1};
	bool dump=false,clear=false,have_buffers=false;
	int option,bus,status=0;
	unsigned long long n=0;
	const char*file=NULL;
	static const struct option options[]={
		{"pid",required_argument,NULL,'p'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	while((option=getopt_long(argc,argv,"dcf:t:T:sb:v:e:h",options,NULL))!=-1)switch(option){
	case 'd':dump=true;break;
	case 'c':clear=true;break;
	case 'f':file=optarg;break;
	case 's':default_level=-1;break;
	case 'p':if(!count(optarg,&n)||n>INT32_MAX)return 2;q.pid=n;break;
	case 't':case 'T':
		if(count(optarg,&n)){
			if(!n)return 2;
			ntail=n>1024?1024:n;
		}else if(option=='t'||!start_time(optarg))return 2;
		if(option=='t')dump=true;
		break;
	case 'v':{
		const char*formats[]={"brief","process","tag","time","threadtime","long","raw","json"};
		bool found=false;
		for(unsigned i=0;i<sizeof(formats)/sizeof(formats[0]);i++)if(!strcmp(optarg,formats[i]))found=true;
		if(!found)return 2;
		format=optarg;
		break;
	}
	case 'b':{
		if(!have_buffers)buffers=0,have_buffers=true;
		char*save,*part;
		for(part=strtok_r(optarg,",",&save);part;part=strtok_r(NULL,",",&save)){
			if(!strcmp(part,"all"))buffers|=7;
			else if(!strcmp(part,"main"))buffers|=1;
			else if(!strcmp(part,"system"))buffers|=2;
			else if(!strcmp(part,"kernel"))buffers|=4;
			else return 2;
		}
		if(!buffers)return 2;
		break;
	}
	case 'e':
		if(use_regex)regfree(&expression);
		if(regcomp(&expression,optarg,REG_EXTENDED|REG_NOSUB))return 2;
		use_regex=true;
		break;
	default:
		puts("Usage: logcat [-d|-c] [-f FILE] [-t N] [-T 'MM-DD HH:MM:SS.mmm'|N] [-s] [--pid PID]\n"
			"              [-e REGEX] [-b main|system|kernel|all] [-v FORMAT] [TAG:V/D/I/W/E/F/S ...]");
		return option=='h'?0:2;
	}
	filters=calloc(argc-optind+1,sizeof(*filters));
	if(!filters)return 1;
	for(int i=optind;i<argc;i++){
		char*colon=strrchr(argv[i],':');
		int level=AUX_LOG_VERBOSE;
		if(colon){
			if(!colon[1]||colon[2]||(level=logcat_priority(colon[1]))< -1)return 2;
			*colon=0;
		}
		if(!argv[i][0])return 2;
		if(!strcmp(argv[i],"*"))default_level=level;
		else filters[nfilters++]=(struct filter){argv[i],level};
	}
	if((bus=ipcbus_create())<0){perror("logcat");return 1;}
	output=file?fopen(file,"a"):stdout;
	if(!output){perror("logcat");status=1;goto out;}
	if(clear){
		ipcbus_result result={.timeout_ms=1000};
		ipcbus_value*args=ipcbus_value_map();
		ipcbus_value_set(args,"buffers",ipcbus_value_int(buffers));
		if(ipcbus_call_method(bus,AUX_LOG_PATH,"Clear",args,&result)<0)status=1;
		else{status=result.status<0;ipcbus_result_release(bus,&result);}
		ipcbus_value_free(args);
		goto out;
	}
	if(ntail&&!(tail=calloc(ntail,sizeof(*tail)))){status=1;goto out;}
	if(!dump&&ipcbus_subscribe(bus,AUX_LOG_PATH,"Follow",on_change,NULL)<0){status=1;goto out;}
	do{
		if(changed){
			changed=false;
			for(unsigned page=0;page<64;page++){
				uint64_t lost=0;
				int r=aux_log_read(bus,&q,collect,NULL,&lost);
				if(r<0){
					if(!dump&&(errno==ENOENT||errno==ECONNRESET||errno==EPIPE||errno==ETIMEDOUT))break;
					perror("logcat: Read");status=1;goto out;
				}
				if(lost)fprintf(stderr,"logcat: %llu records lost\n",(unsigned long long)lost);
				if(r<16)break;
				changed=true;
			}
			if(tail){
				for(size_t i=0;i<tail_count;i++)print_record(&tail[(tail_at+ntail-tail_count+i)%ntail]);
				free(tail),tail=NULL;
			}
			if(fflush(output)||failed){status=1;goto out;}
		}
		if(!dump){
			if(ipcbus_poll(bus,1000)<0&&errno!=EINTR){status=1;break;}
			changed=true;
		}
	}while(!dump);
out:
	if(output&&output!=stdout&&fclose(output))status=1;
	ipcbus_destroy(bus);
	if(use_regex)regfree(&expression);
	free(tail),free(filters);
	return status;
}

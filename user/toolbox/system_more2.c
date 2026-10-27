/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<aux-log.h>
#include<getopt.h>
#include<limits.h>
#include<sys/klog.h>
#include"date_util.h"

static int dmesg_level_bit(const char*name){
	static const char*const names[]={
		"emerg","alert","crit","err","warn","notice","info","debug"
	};
	for(unsigned i=0;i<ARRAY_SIZE(names);i++)if(!strcasecmp(name,names[i]))return 1<<i;
	return 0;
}

static int dmesg_level_mask(const char*text,unsigned*mask){
	char*copy=strdup(text),*save=NULL,*item;
	unsigned value=0;
	if(!copy)return -1;
	for(item=strtok_r(copy,",",&save);item;item=strtok_r(NULL,",",&save)){
		int bit=dmesg_level_bit(item);
		if(!bit){free(copy);return -1;}
		value|=(unsigned)bit;
	}
	free(copy),*mask=value;
	return 0;
}

static unsigned dmesg_line_level(const char*line,size_t length){
	static const char*const labels[]={
		"EMERG:","ALERT:","CRIT:","ERROR:","WARN:","NOTICE:","INFO:","DEBUG:"
	};
	for(unsigned i=0;i<ARRAY_SIZE(labels);i++){
		size_t label_length=strlen(labels[i]);
		for(size_t at=0;at+label_length<=length;at++)
			if(!memcmp(line+at,labels[i],label_length))return 1U<<i;
	}
	return UINT_MAX;
}

static int dmesg_output(char*data,size_t length,unsigned levels,bool no_time,bool ctime,int64_t boot_sec){
	char*line=data,*end=data+length;
	while(line<end){
		char*next=memchr(line,'\n',(size_t)(end-line));
		size_t used=next?(size_t)(next+1-line):(size_t)(end-line);
		char*start=line;
		if(levels!=UINT_MAX&&!(dmesg_line_level(line,used)&levels)){line+=used;continue;}
		if(no_time&&*start=='['){
			char*close=memchr(start,']',used);
			if(close){start=close+1;while((size_t)(start-line)<used&&*start==' ')start++;}
		}
		if(ctime&&!no_time&&*start=='['){
			char*close=memchr(start,']',used),*end=NULL;
			if(close){
				double stamp=strtod(start+1,&end);
				if(end&&end<=close){
					timespec at={0};
					char text[64];
					at.tv_sec=boot_sec+(time_t)stamp;
					at.tv_nsec=(int64_t)((stamp-(double)(time_t)stamp)*1000000000.0);
					if(date_format_time(text,sizeof(text),"%a %b %e %H:%M:%S %Y",&at,false)==0){
						if(full_write(STDOUT_FILENO,"[",1)<0||
						   full_write(STDOUT_FILENO,text,strlen(text))<0||
						   full_write(STDOUT_FILENO,"]",1)<0)return -1;
						start=close+1;
						while((size_t)(start-line)<used&&*start==' ')start++;
					}
				}
			}
		}
		if(full_write(STDOUT_FILENO,start,used-(size_t)(start-line))<0)return -1;
		line+=used;
	}
	return 0;
}

static int dmesg_follow(bool only_new,unsigned levels,bool no_time,bool ctime,int64_t boot_sec){
	char buffer[2048];
	int fd=open("/dev/kmsg",O_RDONLY|(only_new?O_NONBLOCK:0));
	if(fd<0)return -1;
	if(only_new){
		while(read(fd,buffer,sizeof(buffer))>0);
		if(fcntl(fd,F_SETFL,0)<0){close(fd);return -1;}
	}
	for(;;){
		ssize_t got=read(fd,buffer,sizeof(buffer));
		if(got<0&&errno==EINTR)continue;
		if(got<0){close(fd);return -1;}
		if(got&&dmesg_output(buffer,(size_t)got,levels,no_time,ctime,boot_sec)<0){close(fd);return -1;}
	}
}

int dmesg_main(int argc,char**argv){
	static const struct option long_options[]={
		{"clear",no_argument,NULL,'C'},
		{"follow",no_argument,NULL,'w'},
		{"follow-new",no_argument,NULL,'W'},
		{"help",no_argument,NULL,'h'},
		{"level",required_argument,NULL,'l'},
		{"notime",no_argument,NULL,'t'},
		{"ctime",no_argument,NULL,'T'},
		{"read-clear",no_argument,NULL,'c'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	bool clear=false,read_clear=false,follow=false,follow_new=false,no_time=false,ctime=false;
	unsigned levels=UINT_MAX;
	int option,size,got,action=SYSLOG_ACTION_READ_ALL;
	char*buffer;
	timespec realtime={0},boottime={0};
	int64_t boot_sec=0;
	optind=0;
	while((option=getopt_long(argc,argv,"cChl:tTVWw",long_options,NULL))!=-1)switch(option){
		case 'c':read_clear=true;break;case 'C':clear=true;break;
		case 'h':return toolbox_print_help("dmesg")<0?1:0;
		case 'l':if(dmesg_level_mask(optarg,&levels)<0){error_msg("unknown level list '%s'",optarg);return 1;}break;
		case 't':no_time=true;break;case 'w':follow=true;break;case 'W':follow_new=true;break;
		case 'T':ctime=true;break;
		case 'V':return toolbox_print_version("dmesg")<0?1:0;
		default:return 1;
	}
	if(optind<argc){error_msg("unexpected argument '%s'",argv[optind]);return 1;}
	if(clear&&!read_clear&&!follow&&!follow_new)return klogctl(SYSLOG_ACTION_CLEAR,NULL,0)<0?(perror_msg(NULL),1):0;
	if(ctime){
		if(clock_gettime(CLOCK_REALTIME,&realtime)==0&&clock_gettime(CLOCK_BOOTTIME,&boottime)==0)
			boot_sec=(int64_t)realtime.tv_sec-(int64_t)boottime.tv_sec;
		else ctime=false;
	}
	if(follow||follow_new)return dmesg_follow(follow_new,levels,no_time,ctime,boot_sec)<0?(perror_msg("/dev/kmsg"),1):0;
	if((size=klogctl(SYSLOG_ACTION_SIZE_BUFFER,NULL,0))<0){perror_msg(NULL);return 1;}
	if(!(buffer=malloc((size_t)size+1))){perror_msg(NULL);return 1;}
	if(read_clear||clear)action=SYSLOG_ACTION_READ_CLEAR;
	got=klogctl(action,buffer,size);
	if(got<0){perror_msg(NULL);free(buffer);return 1;}
	buffer[got]=0;
	if(dmesg_output(buffer,(size_t)got,levels,no_time,ctime,boot_sec)<0){perror_msg(NULL);free(buffer);return 1;}
	free(buffer);return 0;
}

static int logger_priority(const char*text){
	static const struct{const char*name;int value;}levels[]={
		{"emerg",0},{"alert",1},{"crit",2},{"err",3},{"error",3},
		{"warn",4},{"warning",4},{"notice",5},{"info",6},{"debug",7},
	};
	static const struct{const char*name;int value;}facilities[]={
		{"kern",0},{"user",1},{"mail",2},{"daemon",3},{"auth",4},{"syslog",5},
		{"lpr",6},{"news",7},{"uucp",8},{"cron",9},{"authpriv",10},{"ftp",11},
		{"local0",16},{"local1",17},{"local2",18},{"local3",19},
		{"local4",20},{"local5",21},{"local6",22},{"local7",23},
	};
	char*copy=strdup(text),*level_name,*dot;
	int facility=1,level=-1;
	if(!copy)return -1;
	dot=strchr(copy,'.');
	if(dot)*dot++=0,level_name=dot;
	else level_name=copy;
	if(*copy){
		if(dot){
			facility=-1;
			for(unsigned i=0;i<ARRAY_SIZE(facilities);i++)
				if(!strcasecmp(copy,facilities[i].name))facility=facilities[i].value;
		}
	}
	for(unsigned i=0;i<ARRAY_SIZE(levels);i++)
		if(!strcasecmp(level_name,levels[i].name))level=levels[i].value;
	free(copy);
	return facility<0||level<0?-1:facility*8+level;
}

static int logger_emit(int priority,const char*tag,const char*id,
	const char*message,bool stderr_copy,bool no_act,size_t maximum){
	char*line;
	int length=id?asprintf(&line,"<%d>%s[%s]: %s\n",priority,tag,id,message):
		asprintf(&line,"<%d>%s: %s\n",priority,tag,message);
	if(length<0)return -1;
	if((size_t)length>maximum)length=(int)maximum;
	if(stderr_copy&&full_write(STDERR_FILENO,line,(size_t)length)<0){free(line);return -1;}
	if(!no_act&&aux_log(priority&7,tag,"%.*s",(int)maximum,message)<0){free(line);return -1;}
	free(line);return 0;
}

int logger_main(int argc,char**argv){
	static const struct option long_options[]={
		{"file",required_argument,NULL,'f'},
		{"help",no_argument,NULL,'h'},
		{"id",optional_argument,NULL,'i'},
		{"no-act",no_argument,NULL,1},
		{"priority",required_argument,NULL,'p'},
		{"size",required_argument,NULL,'S'},
		{"skip-empty",no_argument,NULL,'e'},
		{"stderr",no_argument,NULL,'s'},
		{"tag",required_argument,NULL,'t'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	const char*file=NULL,*tag=applet_name,*id=NULL;
	bool skip_empty=false,stderr_copy=false,no_act=false;
	int priority=13,option,status=0;
	size_t maximum=1024;
	char id_buffer[32];
	optind=0;
	while((option=getopt_long(argc,argv,"ef:hip:sS:t:V",long_options,NULL))!=-1)switch(option){
		case 'e':skip_empty=true;break;case 'f':file=optarg;break;
		case 'h':return toolbox_print_help("logger")<0?1:0;
		case 'i':if(optarg)id=optarg;else{snprintf(id_buffer,sizeof(id_buffer),"%d",(int)getpid());id=id_buffer;}break;
		case 'p':priority=logger_priority(optarg);if(priority<0){error_msg("unknown priority '%s'",optarg);return 1;}break;
		case 's':stderr_copy=true;break;
		case 'S':{unsigned long long value;if(!parse_ull(optarg,&value,10)||!value||value>65536)return 1;maximum=(size_t)value;break;}
		case 'V':return toolbox_print_version("logger")<0?1:0;
		case 't':tag=optarg;break;case 1:no_act=true;break;default:return 1;
	}
	if(file||optind==argc){
		char*data=read_all(file?:"-",NULL),*line,*next;
		if(!data){perror_msg(file);status=1;goto out;}
		for(line=data;line;line=next){
			next=strchr(line,'\n');if(next)*next++=0;
			if(skip_empty&&!*line)continue;
			if(logger_emit(priority,tag,id,line,stderr_copy,no_act,maximum)<0){perror_msg(NULL);status=1;break;}
		}
		free(data);
	}else{
		size_t length=0;
		for(int i=optind;i<argc;i++)length+=strlen(argv[i])+(i>optind);
		char*message=malloc(length+1),*at=message;
		if(!message){perror_msg(NULL);status=1;goto out;}
		for(int i=optind;i<argc;i++){if(i>optind)*at++=' ';memcpy(at,argv[i],strlen(argv[i]));at+=strlen(argv[i]);}
		*at=0;
		if(logger_emit(priority,tag,id,message,stderr_copy,no_act,maximum)<0){perror_msg(NULL);status=1;}
		free(message);
	}
	out:return status;
}

static uint64_t cookie_mix(uint64_t state,const unsigned char*data,size_t length){
	for(size_t i=0;i<length;i++){state^=data[i];state*=UINT64_C(1099511628211);state^=state>>29;}
	return state;
}

int mcookie_main(int argc,char**argv){
	static const struct option long_options[]={
		{"file",required_argument,NULL,'f'},
		{"help",no_argument,NULL,'h'},
		{"max-size",required_argument,NULL,'m'},
		{"verbose",no_argument,NULL,'v'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	const char*seed_file=NULL;
	size_t maximum=4096;
	bool verbose=false;
	unsigned char cookie[16],buffer[512];
	uint64_t state=UINT64_C(1469598103934665603);
	int option,fd;
	optind=0;
	while((option=getopt_long(argc,argv,"f:hm:vV",long_options,NULL))!=-1)switch(option){
		case 'f':seed_file=optarg;break;case 'h':return toolbox_print_help("mcookie")<0?1:0;
		case 'm':{unsigned long long value;if(!parse_ull(optarg,&value,10)||value>SIZE_MAX)return 1;maximum=(size_t)value;break;}
		case 'V':return toolbox_print_version("mcookie")<0?1:0;
		case 'v':verbose=true;break;default:return 1;
	}
	if(optind<argc){error_msg("unexpected argument '%s'",argv[optind]);return 1;}
	if((fd=open("/dev/urandom",O_RDONLY))<0||read(fd,cookie,sizeof(cookie))!=(ssize_t)sizeof(cookie)){
		if(fd>=0)close(fd);
		perror_msg("/dev/urandom");
		return 1;
	}
	close(fd),state=cookie_mix(state,cookie,sizeof(cookie));
	if(seed_file){
		fd=!strcmp(seed_file,"-")?STDIN_FILENO:open(seed_file,O_RDONLY);
		if(fd<0){perror_msg(seed_file);return 1;}
		while(maximum){
			ssize_t got=read(fd,buffer,MIN(sizeof(buffer),maximum));
			if(got<0&&errno==EINTR)continue;
			if(got<0){perror_msg(seed_file);if(fd!=STDIN_FILENO)close(fd);return 1;}
			if(!got)break;
			state=cookie_mix(state,buffer,(size_t)got),maximum-=(size_t)got;
		}
		if(fd!=STDIN_FILENO)close(fd);
	}
	for(unsigned i=0;i<sizeof(cookie);i++){
		state^=state<<13;state^=state>>7;state^=state<<17;cookie[i]^=(unsigned char)state;
	}
	if(verbose&&full_write(STDERR_FILENO,
		"Generated a 128-bit magic cookie\n",33)<0)return 1;
	for(unsigned i=0;i<sizeof(cookie);i++)printf("%02x",cookie[i]);
	return putchar('\n')==EOF?1:0;
}

static char*cpuinfo_field(const char*data,const char*field){
	size_t length=strlen(field);
	for(const char*line=data;*line;){
		const char*end=strchrnul(line,'\n'),*colon;
		if((size_t)(end-line)>=length&&!strncasecmp(line,field,length)&&
		   (colon=memchr(line,':',(size_t)(end-line)))){
			const char*value=colon+1;while(value<end&&isspace((unsigned char)*value))value++;
			char*out=malloc((size_t)(end-value)+1);if(!out)return NULL;
			memcpy(out,value,(size_t)(end-value)),out[end-value]=0;return out;
		}
		line=*end?end+1:end;
	}
	return NULL;
}

static unsigned lscpu_count(const char*data){
	unsigned count=0;
	for(const char*line=data;*line;){const char*end=strchrnul(line,'\n');if((size_t)(end-line)>=9&&!memcmp(line,"processor",9))count++;line=*end?end+1:end;}
	return count?:1;
}

static int lscpu_json_string(const char*text){
	char escape[7];
	if(putchar('"')==EOF)return -1;
	for(const unsigned char*at=(const unsigned char*)text;*at;at++){
		if(*at=='"'||*at=='\\'){
			if(putchar('\\')==EOF||putchar(*at)==EOF)return -1;
		}else if(*at=='\n'){
			if(full_write(STDOUT_FILENO,"\\n",2)<0)return -1;
		}else if(*at=='\r'){
			if(full_write(STDOUT_FILENO,"\\r",2)<0)return -1;
		}else if(*at=='\t'){
			if(full_write(STDOUT_FILENO,"\\t",2)<0)return -1;
		}else if(*at<0x20){
			int length=snprintf(escape,sizeof(escape),"\\u%04x",*at);
			if(length!=6||full_write(STDOUT_FILENO,escape,6)<0)return -1;
		}else if(putchar(*at)==EOF)return -1;
	}
	return putchar('"')==EOF?-1:0;
}

int lscpu_main(int argc,char**argv){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},
		{"extended",optional_argument,NULL,'e'},
		{"help",no_argument,NULL,'h'},
		{"hex",no_argument,NULL,'x'},
		{"json",no_argument,NULL,'J'},
		{"online",no_argument,NULL,'b'},
		{"parse",optional_argument,NULL,'p'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	bool json=false,extended=false,parse=false,hex=false;
	int option;
	char*data,*model,*features;
	unsigned count;
	struct utsname uts;
	optind=0;
	while((option=getopt_long(argc,argv,"abe::hJp::Vx",long_options,NULL))!=-1)switch(option){
		case 'a':case 'b':break;case 'e':extended=true;break;case 'p':parse=true;break;
		case 'V':return toolbox_print_version("lscpu")<0?1:0;
		case 'h':return toolbox_print_help("lscpu")<0?1:0;case 'J':json=true;break;case 'x':hex=true;break;default:return 1;
	}
	if(optind<argc){error_msg("unexpected argument '%s'",argv[optind]);return 1;}
	if(!(data=read_all("/proc/cpuinfo",NULL))){perror_msg("/proc/cpuinfo");return 1;}
	if(uname(&uts)<0){perror_msg(NULL);free(data);return 1;}
	count=lscpu_count(data),model=cpuinfo_field(data,"model name"),features=cpuinfo_field(data,"Features");
	if(parse){
		puts("# CPU,Online");for(unsigned i=0;i<count;i++)printf("%u,Y\n",i);
	}else if(extended){
		puts("CPU ONLINE MODELNAME");for(unsigned i=0;i<count;i++)printf("%3u yes    %s\n",i,model?:"unknown");
	}else if(json){
		static const char prefix[]="{\n  \"lscpu\": [\n    {\"field\":\"Architecture:\",\"data\":";
		static const char suffix[]="}\n  ]\n}\n";
		if(full_write(STDOUT_FILENO,prefix,sizeof(prefix)-1)<0)goto output_error;
		if(lscpu_json_string(uts.machine)<0)goto output_error;
		if(printf("},\n    {\"field\":\"CPU(s):\",\"data\":\"%u\"},\n"
		   "    {\"field\":\"Model name:\",\"data\":",count)<0)goto output_error;
		if(lscpu_json_string(model?:"unknown")<0)goto output_error;
		if(full_write(STDOUT_FILENO,suffix,sizeof(suffix)-1)<0)goto output_error;
	}else{
		printf("Architecture:             %s\n",uts.machine);
		printf("Byte Order:               Little Endian\n");
		printf("CPU(s):                   %u\n",count);
		if(hex){unsigned long long mask=count>=64?~UINT64_C(0):(UINT64_C(1)<<count)-1;printf("On-line CPU(s) mask:      %llx\n",mask);}
		else printf("On-line CPU(s) list:      0-%u\n",count-1);
		printf("Model name:               %s\n",model?:"unknown");
		if(features)printf("Flags:                    %s\n",features);
	}
	free(model),free(features),free(data);return 0;
	output_error:free(model),free(features),free(data);return 1;
}

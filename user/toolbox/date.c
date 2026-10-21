/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<time.h>
#include"date_util.h"

static int choose_source(bool*chosen){
	if(*chosen){
		error_msg("the options to specify dates are mutually exclusive");
		return -1;
	}
	*chosen=true;
	return 0;
}

static const char*iso_format(const char*spec){
	if(!spec||!*spec||!strcmp(spec,"date"))return "%Y-%m-%d";
	if(!strcmp(spec,"hours"))return "%Y-%m-%dT%H%:z";
	if(!strcmp(spec,"minutes"))return "%Y-%m-%dT%H:%M%:z";
	if(!strcmp(spec,"seconds"))return "%Y-%m-%dT%H:%M:%S%:z";
	if(!strcmp(spec,"ns"))return "%Y-%m-%dT%H:%M:%S,%N%:z";
	return NULL;
}

static const char*rfc3339_format(const char*spec){
	if(!strcmp(spec,"date"))return "%Y-%m-%d";
	if(!strcmp(spec,"seconds"))return "%Y-%m-%d %H:%M:%S%:z";
	if(!strcmp(spec,"ns"))return "%Y-%m-%d %H:%M:%S.%N%:z";
	return NULL;
}

static int output_date(
	const char*date_text,const char*reference,const char*parse_format,
	const char*format,bool utc,bool set
){
	timespec now={0},stamp;
	char*output=NULL;
	size_t capacity=256;
	int result;
	if(reference){
		struct stat st;
		if(stat(reference,&st)<0){perror_msg(reference);return 1;}
		stamp.tv_sec=st.st_mtime;stamp.tv_nsec=(int64_t)st.st_mtime_nsec;
	}else if(date_text){
		result=date_parse_time(date_text,parse_format,NULL,utc,&stamp);
		if(result==EAGAIN){
			if(clock_gettime(CLOCK_REALTIME,&now)<0){perror_msg(NULL);return 1;}
			result=date_parse_time(date_text,parse_format,&now,utc,&stamp);
		}
		if(result!=0){error_msg("invalid date '%s'",date_text);return 1;}
		if(set&&clock_settime(CLOCK_REALTIME,&stamp)<0){perror_msg("cannot set date");return 1;}
	}else if(clock_gettime(CLOCK_REALTIME,&stamp)<0){perror_msg(NULL);return 1;}
	for(;;){
		char*next=realloc(output,capacity);
		if(!next){free(output);perror_msg(NULL);return 1;}
		output=next;
		result=date_format_time(output,capacity,format,&stamp,utc);
		if(result!=EOVERFLOW||capacity>=1024*1024)break;
		capacity*=2;
	}
	if(result!=0){
		free(output);error_msg("invalid format '%s'",format);return 1;
	}
	if(full_write(1,output,strlen(output))<0||full_write(1,"\n",1)<0){
		free(output);perror_msg(NULL);return 1;
	}
	free(output);
	return 0;
}

int date_main(int argc,char**argv){
	enum{OPT_RFC3339=256,OPT_HELP,OPT_VERSION};
	static const struct option long_options[]={
		{"date",required_argument,NULL,'d'},
		{"file",required_argument,NULL,'f'},
		{"iso-8601",optional_argument,NULL,'I'},
		{"reference",required_argument,NULL,'r'},
		{"rfc-email",no_argument,NULL,'R'},
		{"rfc-3339",required_argument,NULL,OPT_RFC3339},
		{"set",required_argument,NULL,'s'},
		{"universal",no_argument,NULL,'u'},
		{"utc",no_argument,NULL,'u'},
		{"help",no_argument,NULL,OPT_HELP},
		{"version",no_argument,NULL,OPT_VERSION},
		{NULL,0,NULL,0},
	};
	bool utc=false,rfc=false,source=false,set=false;
	const char*date_text=NULL,*reference=NULL,*parse_format=NULL,*date_file=NULL;
	const char*format=NULL,*iso=NULL,*rfc3339=NULL;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"d:f:I::r:Rs:uD:",long_options,NULL))!=-1)
		switch(option){
			case 'd':if(choose_source(&source)<0)return 1;date_text=optarg;break;
			case 's':if(choose_source(&source)<0)return 1;date_text=optarg;set=true;break;
			case 'f':if(choose_source(&source)<0)return 1;date_file=optarg;break;
			case 'I':iso=optarg?:"";rfc=false;rfc3339=NULL;break;
			case 'r':if(choose_source(&source)<0)return 1;reference=optarg;break;
			case 'R':rfc=true;iso=NULL;rfc3339=NULL;break;
			case 'u':utc=true;break;
			case 'D':parse_format=optarg;break;
			case OPT_RFC3339:rfc3339=optarg;rfc=false;iso=NULL;break;
			case OPT_HELP:return toolbox_print_help("date")<0?1:0;
			case OPT_VERSION:return toolbox_print_version("date")<0?1:0;
			default:return 1;
		}
	if(optind<argc&&argv[optind][0]=='+')format=argv[optind++]+1;
	if(optind!=argc){error_msg("extra operand '%s'",argv[optind]);return 1;}
	if(format&&(rfc||iso||rfc3339)){
		error_msg("multiple output formats specified");return 1;
	}
	if(parse_format&&!date_text){error_msg("-D requires -d");return 1;}
	if(!format){
		if(rfc)format="%a, %d %b %Y %H:%M:%S %z";
		else if(rfc3339){
			if(!(format=rfc3339_format(rfc3339))){
				error_msg("invalid argument '%s' for --rfc-3339",rfc3339);return 1;
			}
		}else if(iso){
			if(!(format=iso_format(iso))){error_msg("invalid date '%s' for -I",iso);return 1;}
		}else format="%a %b %e %H:%M:%S %Z %Y";
	}
	if(date_file){
		char*data;
		size_t length,start=0;
		int status=0;
		if(!(data=read_all(!strcmp(date_file,"-")?NULL:date_file,&length))){perror_msg(date_file);return 1;}
		for(size_t at=0;at<=length;at++)if(at==length||data[at]=='\n'){
			char saved;
			if(at==length&&start==length)break;
			saved=data[at];data[at]=0;
			status|=output_date(data+start,NULL,NULL,format,utc,false);
			data[at]=saved;start=at+1;
		}
		free(data);return status;
	}
	return output_date(date_text,reference,parse_format,format,utc,set);
}

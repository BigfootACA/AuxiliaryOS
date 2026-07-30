/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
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

static const char*option_value(int argc,char**argv,int*i,const char*attached){
	if(*attached)return attached;
	if(*i+1>=argc)return NULL;
	(*i)++;
	return argv[*i];
}

static const char*iso_format(const char*spec){
	if(!spec||!*spec||!strcmp(spec,"date"))return "%Y-%m-%d";
	if(!strcmp(spec,"hours"))return "%Y-%m-%dT%H%:z";
	if(!strcmp(spec,"minutes"))return "%Y-%m-%dT%H:%M%:z";
	if(!strcmp(spec,"seconds"))return "%Y-%m-%dT%H:%M:%S%:z";
	if(!strcmp(spec,"ns"))return "%Y-%m-%dT%H:%M:%S,%N%:z";
	return NULL;
}

static const char*long_value(
	int argc,char**argv,int*i,const char*arg,const char*name
){
	size_t length=strlen(name);
	if(strncmp(arg+2,name,length))return NULL;
	if(arg[2+length]=='=')return arg+3+length;
	if(arg[2+length])return NULL;
	if(*i+1>=argc)return (const char*)-1;
	return argv[++*i];
}

int date_main(int argc,char**argv){
	bool utc=false,rfc=false,set=false,source=false;
	const char*date_text=NULL,*reference=NULL,*parse_format=NULL;
	const char*format=NULL,*iso=NULL;
	timespec now={0},stamp;
	char output[1024];
	int i,r;
	for(i=1;i<argc;i++){
		const char*arg=argv[i];
		int j;
		if(option_end(arg)){i++;break;}
		if(arg[0]!='-'||!arg[1])break;
		if(arg[1]=='-'){
			const char*value;
			if(!strcmp(arg,"--utc")||!strcmp(arg,"--universal")){utc=true;continue;}
			if(!strcmp(arg,"--rfc-email")){rfc=true;continue;}
			if(!strcmp(arg,"--iso-8601")){iso="";continue;}
			if(!strncmp(arg,"--iso-8601=",11)){iso=arg+11;continue;}
			value=long_value(argc,argv,&i,arg,"date");
			if(value){
				if(value==(const char*)-1){error_msg("option '--date' requires an argument");return 1;}
				if(choose_source(&source)<0)return 1;
				date_text=value;
				continue;
			}
			value=long_value(argc,argv,&i,arg,"reference");
			if(value){
				if(value==(const char*)-1){error_msg("option '--reference' requires an argument");return 1;}
				if(choose_source(&source)<0)return 1;
				reference=value;
				continue;
			}
			error_msg("unrecognized option '%s'",arg);
			return 1;
		}
		for(j=1;arg[j];j++)switch(arg[j]){
			case 'u':utc=true;break;
			case 'R':rfc=true;break;
			case 'I':
				iso=arg+j+1;
				j=(int)strlen(arg)-1;
				break;
			case 'd':
				if(choose_source(&source)<0)return 1;
				date_text=option_value(argc,argv,&i,arg+j+1);
				if(!date_text){error_msg("option requires an argument -- 'd'");return 1;}
				j=(int)strlen(arg)-1;
				break;
			case 'D':
				parse_format=option_value(argc,argv,&i,arg+j+1);
				if(!parse_format){error_msg("option requires an argument -- 'D'");return 1;}
				j=(int)strlen(arg)-1;
				break;
			case 'r':
				if(choose_source(&source)<0)return 1;
				reference=option_value(argc,argv,&i,arg+j+1);
				if(!reference){error_msg("option requires an argument -- 'r'");return 1;}
				j=(int)strlen(arg)-1;
				break;
			case 's':
				if(choose_source(&source)<0)return 1;
				date_text=option_value(argc,argv,&i,arg+j+1);
				if(!date_text){error_msg("option requires an argument -- 's'");return 1;}
				set=true;
				j=(int)strlen(arg)-1;
				break;
			default:error_msg("invalid option -- '%c'",arg[j]);return 1;
		}
	}
	if(i<argc&&argv[i][0]=='+')format=argv[i++]+1;
	if(i<argc){
		if(source||i+1!=argc){error_msg("invalid argument '%s'",argv[i]);return 1;}
		source=true;
		date_text=argv[i++];
		set=true;
	}
	if(set){error_msg("setting date is not supported");return 1;}
	if(i!=argc){error_msg("extra operand '%s'",argv[i]);return 1;}
	if(rfc&&iso){error_msg("multiple output formats specified");return 1;}
	if(parse_format&&!date_text){error_msg("-D requires -d or -s");return 1;}
	if(reference){
		struct stat st;
		if(stat(reference,&st)<0){perror_msg(reference);return 1;}
		stamp.tv_sec=st.st_mtime;
		stamp.tv_nsec=(int64_t)st.st_mtime_nsec;
	}else if(date_text){
		r=date_parse_time(date_text,parse_format,NULL,&stamp);
		if(r==EAGAIN){
			if(clock_gettime(CLOCK_REALTIME,&now)<0){perror_msg(NULL);return 1;}
			r=date_parse_time(date_text,parse_format,&now,&stamp);
		}
		if(r!=0){error_msg("invalid date '%s'",date_text);return 1;}
	}else if(clock_gettime(CLOCK_REALTIME,&stamp)<0){
		perror_msg(NULL);
		return 1;
	}
	if(!format){
		if(rfc)format="%a, %d %b %Y %H:%M:%S %z";
		else if(iso&&!(format=iso_format(iso))){
			error_msg("invalid date '%s' for -I",iso);
			return 1;
		}else if(!iso)format="%a %b %e %H:%M:%S %Z %Y";
	}
	if(date_format_time(output,sizeof(output),format,&stamp,utc)!=0){
		error_msg("invalid format '%s'",format);
		return 1;
	}
	if(full_write(1,output,strlen(output))<0||full_write(1,"\n",1)<0){
		perror_msg(NULL);
		return 1;
	}
	return 0;
}

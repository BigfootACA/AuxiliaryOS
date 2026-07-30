/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>

typedef struct nl_options{
	char style;
	long long number,increment;
	size_t width;
	const char*separator;
}nl_options;

static const char*nl_value(int argc,char**argv,int*i,const char*arg){
	if(arg[2])return arg+2;
	if(*i+1>=argc)return NULL;
	return argv[++*i];
}

static int nl_number(const char*value,long long*out){
	long long number;
	if(!value||*value<'0'||*value>'9'||
	   !parse_ll(value,&number)||number>INT_MAX){
		error_msg("invalid number '%s'",value);
		return -1;
	}
	*out=number;
	return 0;
}

static int parse_nl(int argc,char**argv,int*at,nl_options*o){
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i],*value;
		unsigned long long width;
		if(option_end(arg)){i++;break;}
		if(!strchr("bisvw",arg[1])){error_msg("invalid option -- '%s'",arg);return -1;}
		value=nl_value(argc,argv,&i,arg);
		if(!value){error_msg("option requires an argument -- '%c'",arg[1]);return -1;}
		if(arg[1]=='b'){
			if(value[1]||!strchr("atn",*value)){error_msg("invalid line numbering style '%s'",value);return -1;}
			o->style=*value;
		}else if(arg[1]=='s')o->separator=value;
		else if(arg[1]=='w'){
			if(!parse_ull(value,&width,10)||width==0||width>1000){error_msg("invalid width '%s'",value);return -1;}
			o->width=(size_t)width;
		}else if(nl_number(value,arg[1]=='i'?&o->increment:&o->number)<0)return -1;
		i++;
	}
	*at=i;
	return 0;
}

static int nl_prefix(const nl_options*o,bool numbered){
	char number[64];
	int n;
	size_t padding;
	if(numbered){
		n=(int)snprintf(number,sizeof(number),"%lld",o->number);
		if(n<0||(size_t)n>=sizeof(number))return -1;
		padding=o->width>(size_t)n?o->width-(size_t)n:0;
		while(padding--)if(full_write(1," ",1)<0)return -1;
		if(full_write(1,number,(size_t)n)<0||
		   full_write(1,o->separator,strlen(o->separator))<0)return -1;
	}else{
		size_t count=o->width+strlen(o->separator);
		while(count--)if(full_write(1," ",1)<0)return -1;
	}
	return 0;
}

static int nl_buffer(nl_options*o,const char*buf,size_t len){
	size_t at=0,start=0;
	while(at<=len){
		bool numbered;
		if(at<len&&buf[at]!='\n'){at++;continue;}
		if(at==len&&start==len)break;
		numbered=o->style=='a'||(o->style=='t'&&at>start);
		if(nl_prefix(o,numbered)<0)return -1;
		if(at>start&&full_write(1,buf+start,at-start)<0)return -1;
		if(full_write(1,"\n",1)<0)return -1;
		if(numbered){
			if(o->number>LONG_LONG_MAX-o->increment)o->number=LONG_LONG_MAX;
			else o->number+=o->increment;
		}
		start=++at;
	}
	return 0;
}

int nl_main(int argc,char**argv){
	nl_options options={.style='t',.number=1,.increment=1,.width=6,.separator="\t"};
	int i,status=0;
	if(parse_nl(argc,argv,&i,&options)<0)return 1;
	if(i==argc){
		char*buf;size_t len;
		if(!(buf=read_all(NULL,&len))){perror_msg(NULL);return 1;}
		status=nl_buffer(&options,buf,len)<0;
		free(buf);
		if(status)perror_msg(NULL);
		return status;
	}
	for(;i<argc;i++){
		char*buf;size_t len;
		if(!(buf=read_all(argv[i],&len))){perror_msg(argv[i]);status=1;continue;}
		if(nl_buffer(&options,buf,len)<0){perror_msg(NULL);status=1;free(buf);break;}
		free(buf);
	}
	return status;
}

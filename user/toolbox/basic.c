/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

int pwd_main(int argc,char**argv){
	char path[2048];
	int i;
	for(i=1;i<argc;i++){
		if(option_end(argv[i]))break;
		if(strcmp(argv[i],"-L")&&strcmp(argv[i],"-P")){
			error_msg("invalid option -- '%s'",argv[i]);
			return 1;
		}
	}
	if(!getcwd(path,sizeof(path))){perror_msg(NULL);return 1;}
	puts(path);
	return 0;
}

static int write_slice(const char*start,size_t len,char terminator){
	return full_write(1,start,len)<0||full_write(1,&terminator,1)<0?-1:0;
}

static int basename_one(const char*path,const char*suffix,char terminator){
	const char*start,*end;
	size_t suffix_len=0;
	if(!*path)return write_slice("",0,terminator);
	end=path+strlen(path);
	while(end>path+1&&end[-1]=='/')end--;
	start=end;
	while(start>path&&start[-1]!='/')start--;
	if(start==end&&end==path+1&&*path=='/')start=path;
	if(suffix){
		suffix_len=strlen(suffix);
		if(suffix_len<(size_t)(end-start)&&
		   !memcmp(end-suffix_len,suffix,suffix_len))end-=suffix_len;
	}
	return write_slice(start,(size_t)(end-start),terminator);
}

int basename_main(int argc,char**argv){
	char**names;
	const char*suffix=NULL;
	bool multiple=false,zero=false,parsing=true;
	size_t count=0;
	int i,status=0;
	if(!(names=calloc((size_t)argc,sizeof(*names)))){perror_msg(NULL);return 1;}
	for(i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(parsing&&arg[0]=='-'&&arg[1]){
			for(int at=1;arg[at];at++){
				if(arg[at]=='a'){multiple=true;continue;}
				if(arg[at]=='z'){zero=true;continue;}
				if(arg[at]=='s'){
					if(arg[at+1])suffix=arg+at+1;
					else if(++i<argc)suffix=argv[i];
					else{error_msg("option requires an argument -- 's'");status=1;goto out;}
					multiple=true;break;
				}
				error_msg("invalid option -- '%c'",arg[at]);status=1;goto out;
			}
			continue;
		}
		names[count++]=arg;
	}
	if(!multiple&&!suffix){
		if(count<1||count>2){error_msg("usage: basename NAME [SUFFIX]");status=1;goto out;}
		if(count==2)suffix=names[1];
		count=1;
	}else if(!count){error_msg("missing operand");status=1;goto out;}
	for(size_t at=0;at<count;at++)if(basename_one(
		names[at],suffix,zero?'\0':'\n'
	)<0){perror_msg(NULL);status=1;break;}
	out:
	free(names);
	return status;
}

static int dirname_one(const char*name,char terminator){
	char*path;
	char*end;
	int status;
	if(!*name)return write_slice(".",1,terminator);
	if(!(path=strdup(name)))return -1;
	end=path+strlen(path);
	while(end>path+1&&end[-1]=='/')end--;
	while(end>path&&end[-1]!='/')end--;
	if(end==path){free(path);return write_slice(".",1,terminator);}
	while(end>path+1&&end[-1]=='/')end--;
	*end=0;
	status=write_slice(path,strlen(path),terminator);
	free(path);
	return status;
}

int dirname_main(int argc,char**argv){
	char**names;
	bool zero=false,parsing=true;
	size_t count=0;
	int i,status=0;
	if(!(names=calloc((size_t)argc,sizeof(*names)))){perror_msg(NULL);return 1;}
	for(i=1;i<argc;i++){
		if(parsing&&option_end(argv[i])){parsing=false;continue;}
		if(parsing&&argv[i][0]=='-'&&argv[i][1]){
			for(int at=1;argv[i][at];at++)if(argv[i][at]=='z')zero=true;
			else{error_msg("invalid option -- '%c'",argv[i][at]);status=1;goto out;}
			continue;
		}
		names[count++]=argv[i];
	}
	if(!count){error_msg("missing operand");status=1;goto out;}
	for(size_t at=0;at<count;at++)
		if(dirname_one(names[at],zero?'\0':'\n')<0){perror_msg(names[at]);status=1;}
	out:
	free(names);
	return status;
}

int clear_main(int argc,char**argv){
	(void)argc;
	(void)argv;
	return full_write(1,"\033[H\033[2J",7)<0?1:0;
}

int true_main(int argc,char**argv){
	(void)argc;
	(void)argv;
	return 0;
}

int false_main(int argc,char**argv){
	(void)argc;
	(void)argv;
	return 1;
}

int uname_main(int argc,char**argv){
	struct utsname u;
	bool flags[8]={false,false,false,false,false,false,false,false};
	bool any=false,parsing=true;
	int i,j;
	if(uname(&u)<0){perror_msg(NULL);return 1;}
	for(i=1;i<argc;i++){
		if(parsing&&option_end(argv[i])){parsing=false;continue;}
		if(!parsing||argv[i][0]!='-'||!argv[i][1]){
			error_msg("extra operand '%s'",argv[i]);
			return 1;
		}
		for(j=1;argv[i][j];j++){
			if(argv[i][j]=='a'){
				memset(flags,1,5*sizeof(*flags));
				flags[7]=true;
				any=true;
			}
			else if(argv[i][j]=='s')flags[0]=any=true;
			else if(argv[i][j]=='n')flags[1]=any=true;
			else if(argv[i][j]=='r')flags[2]=any=true;
			else if(argv[i][j]=='v')flags[3]=any=true;
			else if(argv[i][j]=='m')flags[4]=any=true;
			else if(argv[i][j]=='p')flags[5]=any=true;
			else if(argv[i][j]=='i')flags[6]=any=true;
			else if(argv[i][j]=='o')flags[7]=any=true;
			else{error_msg("invalid option -- '%c'",argv[i][j]);return 1;}
		}
	}
	if(!any)flags[0]=true;
	{
		const char*fields[]={
			u.sysname,u.nodename,u.release,u.version,u.machine,
			"unknown","unknown","BigfootOS"
		};
		bool first=true;
		for(i=0;i<8;i++)if(flags[i]){
			if(!first)put(" ");
			put(fields[i]);
			first=false;
		}
		put("\n");
	}
	return 0;
}

static int decimal_places(const char*s){
	const char*dot=strchr(s,'.');
	const char*end;
	if(!dot)return 0;
	end=dot+1;
	while(*end&&*end!='e'&&*end!='E')end++;
	return (int)(end-dot-1);
}

static bool parse_decimal(const char*s,const char**end_out,double*out){
	const char*p=s;
	double value=0.0,scale=0.1;
	bool negative=false,digit=false;
	int exponent=0,exponent_sign=1;
	if(*p=='+'||*p=='-'){negative=*p=='-';p++;}
	while(isdigit((unsigned char)*p)){value=value*10.0+(double)(*p++-'0');digit=true;}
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
		const char*mark=p++;
		bool exponent_digit=false;
		if(*p=='+'||*p=='-'){exponent_sign=*p=='-'?-1:1;p++;}
		while(isdigit((unsigned char)*p)){
			exponent=exponent*10+(*p++-'0');
			exponent_digit=true;
			if(exponent>308)return false;
		}
		if(!exponent_digit)p=mark;
	}
	while(exponent-->0)value=exponent_sign>0?value*10.0:value/10.0;
	if(negative)value=-value;
	if(end_out)*end_out=p;
	if(out)*out=value;
	return true;
}

static bool parse_decimal_full(const char*s,double*out){
	const char*end;
	return parse_decimal(s,&end,out)&&!*end;
}

int seq_main(int argc,char**argv){
	double first=1.0,step=1.0,last;
	const char*sep="\n";
	bool equal_width=false;
	int i=1,places=0,count=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*value;
		if(option_end(argv[i])){i++;break;}
		if(!strcmp(argv[i],"-w")){equal_width=true;i++;continue;}
		if(!strncmp(argv[i],"-s",2)){
			value=argv[i]+2;
			if(!*value){
				if(++i>=argc){error_msg("option requires an argument -- 's'");return 1;}
				value=argv[i];
			}
			sep=value;
			i++;
			continue;
		}
		break;
	}
	if(argc-i==1){
		if(!parse_decimal_full(argv[i],&last))goto invalid;
		places=decimal_places(argv[i]);
	}
	else if(argc-i==2){
		if(!parse_decimal_full(argv[i],&first)||!parse_decimal_full(argv[i+1],&last))goto invalid;
		places=MAX(decimal_places(argv[i]),decimal_places(argv[i+1]));
	}else if(argc-i==3){
		if(!parse_decimal_full(argv[i],&first)||!parse_decimal_full(argv[i+1],&step)||
		   !parse_decimal_full(argv[i+2],&last))goto invalid;
		places=MAX(decimal_places(argv[i]),MAX(decimal_places(argv[i+1]),decimal_places(argv[i+2])));
	}else{error_msg("usage: seq [FIRST [INCREMENT]] LAST");return 1;}
	if(step==0.0){error_msg("zero increment");return 1;}
	{
		double value;
		int width=0;
		if(equal_width){
			char a[64],b[64];
			snprintf(a,sizeof(a),"%.*f",places,first);
			snprintf(b,sizeof(b),"%.*f",places,last);
			width=(int)MAX(strlen(a),strlen(b));
		}
		for(value=first;
		    step>0.0?value<=last+step/1000000000.0:value>=last+step/1000000000.0;
		    value+=step){
			if(count++)put(sep);
			if(equal_width)printf("%0*.*f",width,places,value);
			else if(places)printf("%.*f",places,value);
			else printf("%.15g",value);
			if(count>10000000){error_msg("too many output lines");return 1;}
		}
	}
	if(count)put("\n");
	return 0;
	invalid:
	error_msg("invalid floating point argument");
	return 1;
}

static bool sleep_value(const char*s,double*out){
	const char*end;
	double value,scale=1.0;
	if(!parse_decimal(s,&end,&value)||value<0.0)return false;
	if(*end&&end[1])return false;
	if(*end=='s'||!*end)scale=1.0;
	else if(*end=='m')scale=60.0;
	else if(*end=='h')scale=3600.0;
	else if(*end=='d')scale=86400.0;
	else return false;
	*out=value*scale;
	return true;
}

int sleep_main(int argc,char**argv){
	double total=0.0,value;
	int i;
	if(argc<2){error_msg("missing operand");return 1;}
	for(i=1;i<argc;i++){
		if(!sleep_value(argv[i],&value)){
			error_msg("invalid time interval '%s'",argv[i]);
			return 1;
		}
		total+=value;
	}
	while(total>0.0){
		double part=MIN(total,3600.0);
		unsigned usec=(unsigned)(part*1000000.0);
		if(usec==0)break;
		if(usleep(usec)<0){
			if(errno==EINTR)continue;
			perror_msg(NULL);return 1;
		}
		total-=part;
	}
	return 0;
}

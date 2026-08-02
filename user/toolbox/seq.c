/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

static bool decimal_full(const char*text,double*out){
	const char*end;
	return parse_decimal(text,&end,out)&&!*end;
}

static int decimal_places(const char*text){
	const char*dot=strchr(text,'.'),*end;
	if(!dot)return 0;
	end=dot+1;
	while(*end&&*end!='e'&&*end!='E')end++;
	return (int)(end-dot-1);
}

static bool valid_format(char*format){
	unsigned conversions=0;
	for(char*at=format;*at;at++){
		if(*at!='%')continue;
		at++;
		if(*at=='%')continue;
		while(*at&&strchr("'-+ #0",*at))at++;
		while(isdigit((unsigned char)*at))at++;
		if(*at=='.'){
			at++;
			while(isdigit((unsigned char)*at))at++;
		}
		if(!*at||!strchr("aAeEfFgG",*at)||++conversions>1)return false;
		if(*at=='F')*at='f';
	}
	return conversions==1;
}

static int seq_options(
	int argc,char**argv,const char**numbers,size_t*number_count,
	const char**separator,char**format,bool*equal_width
){
	bool parsing=true;
	for(int i=1;i<argc;i++){
		char*arg=argv[i];
		double ignored;
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]||decimal_full(arg,&ignored)){
			if(*number_count>=3){error_msg("extra operand '%s'",arg);return -1;}
			numbers[(*number_count)++]=arg;
			continue;
		}
		for(int at=1;arg[at];at++){
			char*value;
			if(arg[at]=='w'){*equal_width=true;continue;}
			if(arg[at]!='f'&&arg[at]!='s'){
				error_msg("invalid option -- '%c'",arg[at]);return -1;
			}
			value=arg[at+1]?arg+at+1:(i+1<argc?argv[++i]:NULL);
			if(!value){error_msg("option requires an argument -- '%c'",arg[at]);return -1;}
			if(arg[at]=='f')*format=value;
			else *separator=value;
			break;
		}
	}
	return 0;
}

int seq_main(int argc,char**argv){
	const char*numbers[3],*separator="\n";
	char*format=NULL;
	size_t number_count=0;
	double first=1.0,step=1.0,last;
	bool equal_width=false;
	int places=0,count=0,width=0;
	if(seq_options(
		argc,argv,numbers,&number_count,&separator,&format,&equal_width
	)<0)return 1;
	if(!number_count){error_msg("missing operand");return 1;}
	if(format&&equal_width){error_msg("format and equal width are mutually exclusive");return 1;}
	if(format&&!valid_format(format)){error_msg("invalid format '%s'",format);return 1;}
	if(number_count==1){
		if(!decimal_full(numbers[0],&last))goto invalid;
		places=decimal_places(numbers[0]);
	}else if(number_count==2){
		if(!decimal_full(numbers[0],&first)||!decimal_full(numbers[1],&last))goto invalid;
		places=MAX(decimal_places(numbers[0]),decimal_places(numbers[1]));
	}else{
		if(!decimal_full(numbers[0],&first)||!decimal_full(numbers[1],&step)||
		   !decimal_full(numbers[2],&last))goto invalid;
		places=MAX(decimal_places(numbers[0]),
			MAX(decimal_places(numbers[1]),decimal_places(numbers[2])));
	}
	if(step==0.0){error_msg("zero increment");return 1;}
	if(equal_width){
		char start[64],end[64];
		snprintf(start,sizeof(start),"%.*f",places,first);
		snprintf(end,sizeof(end),"%.*f",places,last);
		width=(int)MAX(strlen(start),strlen(end));
	}
	for(double value=first;
	    step>0.0?value<=last+step/1000000000.0:value>=last+step/1000000000.0;
	    value+=step){
		if(count++&&full_write(1,separator,strlen(separator))<0)goto output_error;
		if(format?printf(format,value)<0:
		   equal_width?printf("%0*.*f",width,places,value)<0:
		   places?printf("%.*f",places,value)<0:printf("%.15g",value)<0)
			goto output_error;
		if(count>10000000){error_msg("too many output lines");return 1;}
	}
	if(count&&full_write(1,"\n",1)<0)goto output_error;
	return 0;
invalid:
	error_msg("invalid floating point argument");
	return 1;
output_error:
	perror_msg("standard output");
	return 1;
}

/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct strings_options{
	unsigned long long minimum;
	char radix;
	bool filename;
}strings_options;

static bool string_byte(unsigned char byte){
	return isprint(byte)||byte=='\t';
}

static int print_prefix(
	const strings_options*options,const char*name,unsigned long long offset
){
	char buffer[64];
	int length;
	if(options->filename){
		const char*shown=name?:"{standard input}";
		if(full_write(1,shown,strlen(shown))<0||full_write(1,": ",2)<0)return -1;
	}
	if(!options->radix)return 0;
	if(options->radix=='o')length=(int)snprintf(buffer,sizeof(buffer),"%7llo ",offset);
	else if(options->radix=='d')length=(int)snprintf(buffer,sizeof(buffer),"%7llu ",offset);
	else length=(int)snprintf(buffer,sizeof(buffer),"%7llx ",offset);
	return full_write(1,buffer,(size_t)length);
}

static int strings_file(
	const char*path,const strings_options*options
){
	char*data;
	size_t length,at=0;
	data=read_all(path,&length);
	if(!data)return -1;
	while(at<length){
		size_t start;
		while(at<length&&!string_byte((unsigned char)data[at]))at++;
		start=at;
		while(at<length&&string_byte((unsigned char)data[at]))at++;
		if(at-start>=options->minimum){
			if(print_prefix(options,path,(unsigned long long)start)<0||
			   full_write(1,data+start,at-start)<0||full_write(1,"\n",1)<0){
				free(data);return -2;
			}
		}
	}
	free(data);
	return 0;
}

static int strings_number(const char*value,unsigned long long*out){
	if(!parse_ull(value,out,10)||!*out){
		error_msg("invalid minimum string length '%s'",value?:"");return -1;
	}
	return 0;
}

static int parse_strings_options(
	int argc,char**argv,strings_options*options,int*first
){
	int i=1;
	options->minimum=4;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i];
		int at;
		if(option_end(arg)){i++;break;}
		for(at=1;arg[at];at++){
			const char*value;
			if(arg[at]=='f'){options->filename=true;continue;}
			if(arg[at]=='o'){options->radix='o';continue;}
			if(arg[at]!='n'&&arg[at]!='t'){
				error_msg("invalid option -- '%c'",arg[at]);return -1;
			}
			value=arg[at+1]?arg+at+1:(i+1<argc?argv[++i]:NULL);
			if(!value){error_msg("option requires an argument -- '%c'",arg[at]);return -1;}
			if(arg[at]=='n'){
				if(strings_number(value,&options->minimum)<0)return -1;
			}else{
				if(value[1]||(value[0]!='o'&&value[0]!='d'&&value[0]!='x')){
					error_msg("invalid radix '%s'",value);return -1;
				}
				options->radix=value[0];
			}
			break;
		}
		i++;
	}
	*first=i;
	return 0;
}

int strings_main(int argc,char**argv){
	strings_options options={0};
	int i,status=0;
	if(parse_strings_options(argc,argv,&options,&i)<0)return 1;
	if(i==argc){
		int result=strings_file(NULL,&options);
		if(result<0)perror_msg(result==-2?"standard output":NULL);
		return result<0?1:0;
	}
	for(;i<argc;i++){
		int result=strings_file(argv[i],&options);
		if(result<0){perror_msg(result==-2?"standard output":argv[i]);status=1;}
		if(result==-2)break;
	}
	return status;
}

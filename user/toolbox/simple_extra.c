/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

static char*yes_line(int argc,char**argv,size_t*line_len){
	char*line,*at;
	size_t len=1;
	int i;
	if(argc==1){
		line=malloc(2);
		if(line)memcpy(line,"y\n",2);
		*line_len=2;
		return line;
	}
	for(i=1;i<argc;i++){
		size_t arg_len=strlen(argv[i]);
		if(i>1){
			if(len==SIZE_MAX){errno=ENOMEM;return NULL;}
			len++;
		}
		if(arg_len>SIZE_MAX-len){errno=ENOMEM;return NULL;}
		len+=arg_len;
	}
	line=malloc(len);
	if(!line)return NULL;
	at=line;
	for(i=1;i<argc;i++){
		size_t arg_len=strlen(argv[i]);
		if(i>1)*at++=' ';
		memcpy(at,argv[i],arg_len);
		at+=arg_len;
	}
	*at='\n';
	*line_len=len;
	return line;
}

int yes_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,1},
		{NULL,0,NULL,0},
	};
	char*line;
	size_t len;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"",long_options,NULL))!=-1)switch(option){
		case 1:return toolbox_print_help("yes")<0?1:0;
		default:return 1;
	}
	argc-=optind-1;
	argv+=optind-1;
	line=yes_line(argc,argv,&len);
	if(!line){perror_msg(NULL);return 1;}
	for(;;)if(full_write(1,line,len)<0){
		perror_msg(NULL);
		free(line);
		return 1;
	}
}

int usleep_main(int argc,char**argv){
	unsigned long long value;
	int i=1;
	if(i<argc&&option_end(argv[i]))i++;
	if(argc-i!=1){error_msg("usage: usleep N");return 1;}
	if(argv[i][0]<'0'||argv[i][0]>'9'||
	   !parse_ull(argv[i],&value,10)||value>UINT_MAX){
		error_msg("invalid number '%s'",argv[i]);
		return 1;
	}
	if(usleep((unsigned)value)<0){perror_msg(NULL);return 1;}
	return 0;
}

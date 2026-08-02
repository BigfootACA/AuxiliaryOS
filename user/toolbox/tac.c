/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

static int tac_file(const char*path,const char*separator,bool before){
	char*data;
	size_t length,separator_length,boundary_count=1,*boundaries;
	data=read_all(path,&length);
	if(!data)return -1;
	separator_length=strlen(separator);
	if(!separator_length){
		int result=full_write(1,data,length);
		free(data);
		return result<0?-2:0;
	}
	if(length/separator_length>(size_t)-1/sizeof(*boundaries)-2){
		free(data);errno=ENOMEM;return -1;
	}
	boundaries=malloc((length/separator_length+2)*sizeof(*boundaries));
	if(!boundaries){free(data);return -1;}
	boundaries[0]=0;
	for(size_t at=0;at+separator_length<=length;){
		char*match=memmem(data+at,length-at,separator,separator_length);
		if(!match)break;
		at=(size_t)(match-data)+separator_length;
		boundaries[boundary_count++]=before?at-separator_length:at;
	}
	if(boundaries[boundary_count-1]!=length)
		boundaries[boundary_count++]=length;
	for(size_t at=boundary_count-1;at>0;at--)
		if(full_write(
			1,data+boundaries[at-1],boundaries[at]-boundaries[at-1]
		)<0){free(boundaries);free(data);return -2;}
	free(boundaries);
	free(data);
	return 0;
}

int tac_main(int argc,char**argv){
	const char*separator="\n";
	bool before=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"bs:",NULL,NULL))!=-1)switch(option){
		case 'b':before=true;break;
		case 's':separator=optarg;break;
		default:return 1;
	}
	if(optind==argc){
		int result=tac_file(NULL,separator,before);
		if(result<0)perror_msg(result==-2?"standard output":NULL);
		return result<0?1:0;
	}
	for(;optind<argc;optind++){
		int result=tac_file(argv[optind],separator,before);
		if(result<0){
			perror_msg(result==-2?"standard output":argv[optind]);status=1;
		}
		if(result==-2)break;
	}
	return status;
}

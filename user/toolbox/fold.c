/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

static size_t next_column(unsigned char ch,size_t column,bool bytes){
	if(bytes)return column+1;
	if(ch=='\b')return column?column-1:0;
	if(ch=='\r')return 0;
	if(ch=='\t')return (column+8)&~(size_t)7;
	return column+1;
}

static int fold_segment(
	const char*data,size_t length,size_t width,bool bytes,bool spaces
){
	size_t start=0;
	while(start<length){
		size_t at=start,column=0,last_blank=(size_t)-1;
		while(at<length){
			unsigned char ch=(unsigned char)data[at];
			size_t next=next_column(ch,column,bytes);
			if(next>width&&at>start)break;
			column=next;
			if(ch==' '||ch=='\t')last_blank=at;
			at++;
			if(next>width)break;
		}
		if(at==length){
			if(full_write(1,data+start,length-start)<0)return -1;
			break;
		}
		if(spaces&&last_blank!=(size_t)-1){
			at=last_blank+1;
			if(full_write(1,data+start,at-start)<0)return -1;
		}else if(full_write(1,data+start,at-start)<0)return -1;
		if(full_write(1,"\n",1)<0)return -1;
		start=at;
	}
	return 0;
}

static int fold_file(
	const char*path,size_t width,bool bytes,bool spaces
){
	char*data;
	size_t length,start=0,at;
	data=read_all(path,&length);
	if(!data)return -1;
	for(at=0;at<length;at++)if(data[at]=='\n'){
		if(fold_segment(data+start,at-start,width,bytes,spaces)<0)goto output_fail;
		if(full_write(1,"\n",1)<0)goto output_fail;
		start=at+1;
	}
	if(start<length&&fold_segment(data+start,length-start,width,bytes,spaces)<0)
		goto output_fail;
	free(data);
	return 0;
output_fail:
	free(data);
	return -2;
}

int fold_main(int argc,char**argv){
	bool bytes=false,spaces=false;
	unsigned long long parsed=80;
	size_t width;
	int i=1,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i];
		int at;
		if(option_end(arg)){i++;break;}
		if(isdigit((unsigned char)arg[1])){
			if(!parse_ull(arg+1,&parsed,10)||!parsed||parsed>(size_t)-1){
				error_msg("invalid number of columns: '%s'",arg+1);return 1;
			}
			i++;continue;
		}
		for(at=1;arg[at];at++){
			const char*value;
			if(arg[at]=='b'){bytes=true;continue;}
			if(arg[at]=='s'){spaces=true;continue;}
			if(arg[at]!='w'){error_msg("invalid option -- '%c'",arg[at]);return 1;}
			value=arg[at+1]?arg+at+1:(i+1<argc?argv[++i]:NULL);
			if(!parse_ull(value,&parsed,10)||!parsed||parsed>(size_t)-1){
				error_msg("invalid number of columns: '%s'",value?:"");return 1;
			}
			break;
		}
		i++;
	}
	width=(size_t)parsed;
	if(i==argc){
		int result=fold_file(NULL,width,bytes,spaces);
		if(result<0)perror_msg(result==-2?"standard output":NULL);
		return result<0?1:0;
	}
	for(;i<argc;i++){
		int result=fold_file(argv[i],width,bytes,spaces);
		if(result<0){perror_msg(result==-2?"standard output":argv[i]);status=1;}
		if(result==-2)break;
	}
	return status;
}

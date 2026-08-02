/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef enum fold_mode{
	FOLD_COLUMNS,
	FOLD_BYTES,
	FOLD_CHARACTERS,
}fold_mode;

static size_t next_column(
	const char*data,size_t length,size_t column,fold_mode mode,size_t*used
){
	uint32_t codepoint;
	bool valid;
	int width;
	if(mode==FOLD_BYTES){*used=1;return column+1;}
	*used=utf8_decode(data,length,&codepoint,&valid);
	if(!valid)return column+1;
	if(codepoint=='\b')return column?column-1:0;
	if(codepoint=='\r')return 0;
	if(codepoint=='\t')return (column+8)&~(size_t)7;
	if(mode==FOLD_CHARACTERS)return column+1;
	width=unicode_width(codepoint);
	return width>0?column+(size_t)width:column;
}

static int fold_segment(
	const char*data,size_t length,size_t width,fold_mode mode,bool spaces
){
	size_t start=0;
	while(start<length){
		size_t at=start,column=0,last_blank=(size_t)-1,last_blank_end=0;
		while(at<length){
			size_t used,next=next_column(data+at,length-at,column,mode,&used);
			if(next>width&&at>start)break;
			column=next;
			if(data[at]==' '||data[at]=='\t'){
				last_blank=at;last_blank_end=at+used;
			}
			at+=used;
			if(next>width)break;
		}
		if(at==length){
			if(full_write(1,data+start,length-start)<0)return -1;
			break;
		}
		if(spaces&&last_blank!=(size_t)-1){
			at=last_blank_end;
			if(full_write(1,data+start,at-start)<0)return -1;
		}else if(full_write(1,data+start,at-start)<0)return -1;
		if(full_write(1,"\n",1)<0)return -1;
		start=at;
	}
	return 0;
}

static int fold_file(
	const char*path,size_t width,fold_mode mode,bool spaces
){
	char*data;
	size_t length,start=0,at;
	data=read_all(path,&length);
	if(!data)return -1;
	for(at=0;at<length;at++)if(data[at]=='\n'){
		if(fold_segment(data+start,at-start,width,mode,spaces)<0)goto output_fail;
		if(full_write(1,"\n",1)<0)goto output_fail;
		start=at+1;
	}
	if(start<length&&fold_segment(data+start,length-start,width,mode,spaces)<0)
		goto output_fail;
	free(data);
	return 0;
output_fail:
	free(data);
	return -2;
}

int fold_main(int argc,char**argv){
	fold_mode mode=FOLD_COLUMNS;
	bool spaces=false,parsing=true;
	unsigned long long parsed=80;
	size_t width;
	char**files;
	size_t file_count=0;
	int status=0;
	if(!(files=calloc((size_t)argc+1,sizeof(*files)))){perror_msg(NULL);return 1;}
	for(int i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){files[file_count++]=arg;continue;}
		if(isdigit((unsigned char)arg[1])){
			if(!parse_ull(arg+1,&parsed,10)||!parsed||parsed>(size_t)-1){
				error_msg("invalid number of columns: '%s'",arg+1);goto parse_fail;
			}
			continue;
		}
		for(int at=1;arg[at];at++){
			const char*value;
			if(arg[at]=='b'){mode=FOLD_BYTES;continue;}
			if(arg[at]=='c'){mode=FOLD_CHARACTERS;continue;}
			if(arg[at]=='s'){spaces=true;continue;}
			if(arg[at]!='w'){error_msg("invalid option -- '%c'",arg[at]);goto parse_fail;}
			value=arg[at+1]?arg+at+1:(i+1<argc?argv[++i]:NULL);
			if(!parse_ull(value,&parsed,10)||!parsed||parsed>(size_t)-1){
				error_msg("invalid number of columns: '%s'",value?:"");goto parse_fail;
			}
			break;
		}
	}
	width=(size_t)parsed;
	if(!file_count)files[file_count++]=NULL;
	for(size_t at=0;at<file_count;at++){
		int result=fold_file(files[at],width,mode,spaces);
		if(result<0){perror_msg(result==-2?"standard output":files[at]);status=1;}
		if(result==-2)break;
	}
	free(files);
	return status;
parse_fail:
	free(files);
	return 1;
}

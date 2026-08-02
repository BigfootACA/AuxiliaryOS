/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct counts{
	unsigned long long lines,words,chars,bytes,max_line;
}counts;

typedef struct count_options{
	bool lines,words,chars,bytes,max_line,selected;
}count_options;

static int count_file(const char*path,counts*out){
	char*buffer;
	size_t length,at=0,column=0;
	bool word=false;
	memset(out,0,sizeof(*out));
	if(!(buffer=read_all(path,&length)))return -1;
	out->bytes=length;
	while(at<length){
		uint32_t codepoint;
		bool valid;
		size_t used=utf8_decode(buffer+at,length-at,&codepoint,&valid);
		at+=used;
		if(valid)out->chars++;
		if(valid&&unicode_space(codepoint))word=false;
		else if(!word){out->words++;word=true;}
		if(valid&&codepoint=='\n'){
			out->lines++;
			column=0;
		}else if(valid&&codepoint=='\r')column=0;
		else if(valid&&codepoint=='\t')column=(column+8)&~(size_t)7;
		else if(valid){
			int width=unicode_width(codepoint);
			if(width>0)column+=(size_t)width;
		}
		out->max_line=MAX(out->max_line,column);
	}
	free(buffer);
	return 0;
}

static int append_count(
	char*buffer,size_t capacity,size_t*used,unsigned long long value,bool padded
){
	int length=snprintf(
		buffer+*used,capacity-*used,padded?"%9llu":"%llu",value
	);
	if(length<0||(size_t)length>=capacity-*used){errno=EOVERFLOW;return -1;}
	*used+=(size_t)length;
	return 0;
}

static int print_counts(
	const counts*value,const count_options*options,const char*name
){
	char*buffer;
	size_t capacity=(name?strlen(name):0)+128,used=0;
	int columns=(options->lines?1:0)+(options->words?1:0)+
		(options->chars?1:0)+(options->bytes?1:0)+(options->max_line?1:0);
	if(capacity<128){errno=EOVERFLOW;return -1;}
	if(!(buffer=malloc(capacity)))return -1;
#define PRINT_COUNT(field) do{if(append_count(\
	buffer,capacity,&used,value->field,columns>1)<0)goto fail;}while(0)
	if(options->lines)PRINT_COUNT(lines);
	if(options->words)PRINT_COUNT(words);
	if(options->chars)PRINT_COUNT(chars);
	if(options->bytes)PRINT_COUNT(bytes);
	if(options->max_line)PRINT_COUNT(max_line);
#undef PRINT_COUNT
	if(name){
		buffer[used++]=' ';
		memcpy(buffer+used,name,strlen(name));
		used+=strlen(name);
	}
	buffer[used++]='\n';
	if(full_write(1,buffer,used)<0)goto fail;
	free(buffer);
	return 0;
fail:
	free(buffer);
	return -1;
}

static int parse_options(
	int argc,char**argv,count_options*options,char**files,size_t*file_count
){
	bool parsing=true;
	for(int i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){files[(*file_count)++]=arg;continue;}
		for(int at=1;arg[at];at++)switch(arg[at]){
			case 'l':options->lines=options->selected=true;break;
			case 'w':options->words=options->selected=true;break;
			case 'm':options->chars=options->selected=true;break;
			case 'c':options->bytes=options->selected=true;break;
			case 'L':options->max_line=options->selected=true;break;
			default:error_msg("invalid option -- '%c'",arg[at]);return -1;
		}
	}
	return 0;
}

int wc_main(int argc,char**argv){
	count_options options={0};
	counts total={0};
	char**files;
	size_t file_count=0;
	int status=0;
	if(!(files=calloc((size_t)argc+1,sizeof(*files)))){perror_msg(NULL);return 1;}
	if(parse_options(argc,argv,&options,files,&file_count)<0){free(files);return 1;}
	if(!options.selected)options.lines=options.words=options.bytes=true;
	if(!file_count)files[file_count++]=NULL;
	for(size_t at=0;at<file_count;at++){
		counts value;
		const char*path=files[at];
		if(count_file(path,&value)<0){perror_msg(path);status=1;continue;}
		if(print_counts(&value,&options,path)<0){
			perror_msg("standard output");status=1;
		}
		total.lines+=value.lines;total.words+=value.words;
		total.chars+=value.chars;total.bytes+=value.bytes;
		total.max_line=MAX(total.max_line,value.max_line);
	}
	if(file_count>1&&print_counts(&total,&options,"total")<0){
		perror_msg("standard output");status=1;
	}
	free(files);
	return status;
}

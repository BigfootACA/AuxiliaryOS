/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

typedef struct counts{
	unsigned long long lines,words,chars,bytes,max_line;
}counts;

typedef struct count_options{
	bool lines,words,chars,bytes,max_line,selected;
	bool debug;
	int total_mode;
	const char*files0_from;
}count_options;

enum{WC_TOTAL_AUTO,WC_TOTAL_ALWAYS,WC_TOTAL_ONLY,WC_TOTAL_NEVER};

static int count_file(const char*path,counts*out){
	char buffer[2048+4];
	size_t carry=0,column=0;
	bool word=false;
	int fd=!path||!strcmp(path,"-")?0:open(path,O_RDONLY);
	if(fd<0)return -1;
	memset(out,0,sizeof(*out));
	for(;;){
		ssize_t got=read(fd,buffer+carry,sizeof(buffer)-carry);
		bool eof;
		size_t length,at=0;
		if(got<0&&errno==EINTR)continue;
		if(got<0){if(fd!=0)close(fd);return -1;}
		eof=got==0;length=carry+(size_t)MAX(got,0);out->bytes+=(size_t)MAX(got,0);
		while(at<length){
			uint32_t codepoint;
			bool valid;
			unsigned char lead=(unsigned char)buffer[at];
			size_t expected=lead>=0xf0&&lead<=0xf4?4:
				lead>=0xe0&&lead<=0xef?3:lead>=0xc2&&lead<=0xdf?2:1;
			if(!eof&&at+expected>length)break;
			size_t used=utf8_decode(buffer+at,length-at,&codepoint,&valid);
			at+=used;if(valid)out->chars++;
			if(valid&&unicode_space(codepoint))word=false;
			else if(!word){out->words++;word=true;}
			if(valid&&codepoint=='\n'){out->lines++;column=0;}
			else if(valid&&(codepoint=='\r'||codepoint=='\f'))column=0;
			else if(valid&&codepoint=='\b'){if(column)column--;}
			else if(valid&&codepoint=='\t')column=(column+8)&~(size_t)7;
			else if(valid){
				int width=unicode_width(codepoint);
				if(width>0)column+=(size_t)width;
			}
			out->max_line=MAX(out->max_line,column);
		}
		carry=length-at;
		if(carry)memmove(buffer,buffer+at,carry);
		if(eof)break;
	}
	if(fd!=0&&close(fd)<0)return -1;
	return 0;
}

static int append_count(
	char*buffer,size_t capacity,size_t*used,unsigned long long value,
	size_t width,bool first
){
	int length=snprintf(
		buffer+*used,capacity-*used,first?"%*llu":" %*llu",(int)width,value
	);
	if(length<0||(size_t)length>=capacity-*used){errno=EOVERFLOW;return -1;}
	*used+=(size_t)length;
	return 0;
}

static int print_counts(
	const counts*value,const count_options*options,const char*name,size_t width
){
	char*buffer;
	size_t capacity=(name?strlen(name):0)+128,used=0;
	bool first=true;
	if(capacity<128){errno=EOVERFLOW;return -1;}
	if(!(buffer=malloc(capacity)))return -1;
#define PRINT_COUNT(field) do{\
	if(append_count(buffer,capacity,&used,value->field,width,first)<0){goto fail;}\
	first=false;\
}while(0)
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

static int parse_options(int argc,char**argv,count_options*options,int*first){
	static const struct option long_options[]={
		{"bytes",no_argument,NULL,'c'},{"chars",no_argument,NULL,'m'},
		{"debug",no_argument,NULL,260},
		{"lines",no_argument,NULL,'l'},{"max-line-length",no_argument,NULL,'L'},
		{"words",no_argument,NULL,'w'},{"files0-from",required_argument,NULL,256},
		{"total",required_argument,NULL,257},{"help",no_argument,NULL,258},
		{"version",no_argument,NULL,259},
		{NULL,0,NULL,0},
	};
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"cLlmw",long_options,NULL))!=-1)switch(option){
		case 'l':options->lines=options->selected=true;break;
		case 'w':options->words=options->selected=true;break;
		case 'm':options->chars=options->selected=true;break;
		case 'c':options->bytes=options->selected=true;break;
		case 'L':options->max_line=options->selected=true;break;
		case 260:options->debug=true;break;
		case 256:options->files0_from=optarg;break;
		case 257:
			if(!strcmp(optarg,"auto"))options->total_mode=WC_TOTAL_AUTO;
			else if(!strcmp(optarg,"always"))options->total_mode=WC_TOTAL_ALWAYS;
			else if(!strcmp(optarg,"only"))options->total_mode=WC_TOTAL_ONLY;
			else if(!strcmp(optarg,"never"))options->total_mode=WC_TOTAL_NEVER;
			else{error_msg("invalid total mode '%s'",optarg);return -1;}
			break;
		case 258:return toolbox_print_help("wc")==0?1:-1;
		case 259:return toolbox_print_version("wc")==0?1:-1;
		default:return -1;
	}
	*first=optind;return 0;
}

static int files0_list(const char*path,char***out,size_t*count){
	char*data;
	size_t length,start=0,capacity=0;
	char**files=NULL;
	int status=0;
	if(!(data=read_all(!strcmp(path,"-")?NULL:path,&length)))return -1;
	for(size_t at=0;at<=length;at++)if(at==length||data[at]=='\0'){
		char**next;
		if(at==length&&start==length)break;
		if(at==start){
			error_msg("%s:%llu: zero-length file name",path,(unsigned long long)at+1);
			status=1;start=at+1;continue;
		}
		if(*count==capacity){
			capacity=capacity?capacity*2:16;
			if(!(next=realloc(files,capacity*sizeof(*files)))){free(data);goto fail;}
			files=next;
		}
		if(!(files[*count]=strndup(data+start,at-start))){free(data);goto fail;}
		(*count)++;start=at+1;
	}
	free(data);*out=files;return status;
fail:
	for(size_t i=0;i<*count;i++)free(files[i]);
	free(files);return -1;
}

int wc_main(int argc,char**argv){
	count_options options={0};
	counts total={0};
	counts*values=NULL;
	bool*valid=NULL;
	char**files=NULL;
	size_t file_count=0,width=1;
	int status=0,first,parsed=parse_options(argc,argv,&options,&first);
	bool allocated_files=false;
	if(parsed)return parsed<0?1:0;
	if(options.files0_from){
		int list_status;
		if(first<argc){error_msg("extra operand '%s'",argv[first]);return 1;}
		list_status=files0_list(options.files0_from,&files,&file_count);
		if(list_status<0){perror_msg(options.files0_from);return 1;}
		if(list_status>0)status=1;
		allocated_files=true;
	}else{
		files=argv+first;file_count=(size_t)(argc-first);
	}
	if(!options.selected)options.lines=options.words=options.bytes=true;
	if(!file_count&&!options.files0_from){
		static char*standard_input[]={NULL};
		files=standard_input;file_count=1;
	}
	if(file_count&&(!(values=calloc(file_count,sizeof(*values)))||
	   !(valid=calloc(file_count,sizeof(*valid))))){
		perror_msg(NULL);status=1;goto out;
	}
	for(size_t at=0;at<file_count;at++){
		const char*path=files[at];
		if(options.files0_from&&!strcmp(options.files0_from,"-")&&path&&!strcmp(path,"-")){
			error_msg("when reading file names from standard input, no file name of '-' is allowed");
			status=1;continue;
		}
		if(options.debug)error_msg("counting '%s' as a UTF-8 byte stream",path?:"standard input");
		if(count_file(path,&values[at])<0){perror_msg(path);status=1;continue;}
		valid[at]=true;
		total.lines+=values[at].lines;total.words+=values[at].words;
		total.chars+=values[at].chars;total.bytes+=values[at].bytes;
		total.max_line=MAX(total.max_line,values[at].max_line);
	}
	{
		unsigned long long maximum=0;
#define MAX_SELECTED(value) do{\
		if(options.lines)maximum=MAX(maximum,(value).lines);\
		if(options.words)maximum=MAX(maximum,(value).words);\
		if(options.chars)maximum=MAX(maximum,(value).chars);\
		if(options.bytes)maximum=MAX(maximum,(value).bytes);\
		if(options.max_line)maximum=MAX(maximum,(value).max_line);\
	}while(0)
		for(size_t at=0;at<file_count;at++)if(valid[at])MAX_SELECTED(values[at]);
		MAX_SELECTED(total);
#undef MAX_SELECTED
		while(maximum>=10){maximum/=10;width++;}
		if(file_count==1&&(!files[0]||!strcmp(files[0],"-"))&&
		   ((options.lines?1:0)+(options.words?1:0)+(options.chars?1:0)+
		    (options.bytes?1:0)+(options.max_line?1:0)>1))width=MAX(width,(size_t)7);
	}
	if(options.total_mode!=WC_TOTAL_ONLY)for(size_t at=0;at<file_count;at++)if(valid[at]&&
	   print_counts(&values[at],&options,files[at],width)<0){
		perror_msg("standard output");status=1;break;
	}
	if(options.total_mode!=WC_TOTAL_NEVER&&
	   (options.total_mode==WC_TOTAL_ALWAYS||options.total_mode==WC_TOTAL_ONLY||file_count>1)&&
	   print_counts(&total,&options,
		options.total_mode==WC_TOTAL_ONLY?NULL:"total",width)<0){
		perror_msg("standard output");status=1;
	}
	out:
	free(values);free(valid);
	if(allocated_files){for(size_t i=0;i<file_count;i++)free(files[i]);free(files);}
	return status;
}

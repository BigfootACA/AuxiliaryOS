/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

typedef struct strings_options{
	unsigned long long minimum;
	const char*separator;
	char radix,encoding;
	bool filename,all_whitespace;
}strings_options;

typedef struct strings_state{
	unsigned char*pending;
	size_t pending_length;
	unsigned char unit[4];
	size_t unit_length;
	unsigned long long offset,start;
	bool emitted;
}strings_state;

static bool string_byte(
	unsigned char byte,const strings_options*options,bool eight_bit
){
	return isprint(byte)||(eight_bit&&byte>=0x80)||
		(options->all_whitespace?isspace(byte):byte=='\t');
}

static size_t encoding_width(char encoding){
	if(encoding=='b'||encoding=='l')return 2;
	if(encoding=='B'||encoding=='L')return 4;
	return 1;
}

static bool decode_unit(
	const unsigned char*unit,const strings_options*options,unsigned char*out
){
	size_t width=encoding_width(options->encoding);
	bool little=options->encoding=='l'||options->encoding=='L';
	size_t character=little?0:width-1;
	for(size_t at=0;at<width;at++)
		if(at!=character&&unit[at])return false;
	*out=unit[character];
	return string_byte(*out,options,options->encoding=='S');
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

static int finish_run(
	strings_state*state,const strings_options*options
){
	if(state->emitted){
		if(full_write(1,options->separator,strlen(options->separator))<0)return -1;
	}
	state->pending_length=0;
	state->emitted=false;
	return 0;
}

static int scan_character(
	strings_state*state,const strings_options*options,const char*name,
	unsigned char byte
){
	if(!state->pending_length&&!state->emitted)
		state->start=state->offset-encoding_width(options->encoding)+1;
	if(state->emitted)return full_write(1,&byte,1);
	state->pending[state->pending_length++]=byte;
	if(state->pending_length<options->minimum)return 0;
	if(print_prefix(options,name,state->start)<0||
	   full_write(1,state->pending,state->pending_length)<0)return -1;
	state->pending_length=0;
	state->emitted=true;
	return 0;
}

static int scan_byte(
	strings_state*state,const strings_options*options,const char*name,
	unsigned char byte
){
	size_t width=encoding_width(options->encoding);
	unsigned char character;
	state->unit[state->unit_length++]=byte;
	if(state->unit_length<width)return 0;
	if(decode_unit(state->unit,options,&character)){
		state->unit_length=0;
		return scan_character(state,options,name,character);
	}
	if(finish_run(state,options)<0)return -1;
	if(width>1){
		memmove(state->unit,state->unit+1,width-1);
		state->unit_length=width-1;
	}else state->unit_length=0;
	return 0;
}

static int strings_file(const char*path,const strings_options*options){
	strings_state state={0};
	unsigned char buffer[2048];
	int fd=path?open(path,O_RDONLY):0,result=0;
	if(fd<0)return -1;
	if(!(state.pending=malloc((size_t)options->minimum))){
		if(fd)close(fd);
		return -1;
	}
	for(;;){
		ssize_t length=read(fd,buffer,sizeof(buffer));
		if(length<0&&errno==EINTR)continue;
		if(length<0){result=-1;break;}
		if(!length){if(finish_run(&state,options)<0)result=-2;break;}
		for(ssize_t at=0;at<length;at++,state.offset++)
			if(scan_byte(&state,options,path,buffer[at])<0){result=-2;goto out;}
	}
	out:
	free(state.pending);
	if(fd&&close(fd)<0&&result==0)result=-1;
	return result;
}

static int strings_number(const char*value,unsigned long long*out){
	if(!parse_ull(value,out,10)||!*out||*out>(unsigned long long)(size_t)-1){
		error_msg("invalid minimum string length '%s'",value?:"");return -1;
	}
	return 0;
}

static bool decimal_option(const char*arg){
	if(!arg||arg[0]!='-'||!isdigit((unsigned char)arg[1]))return false;
	for(size_t at=2;arg[at];at++)if(!isdigit((unsigned char)arg[at]))return false;
	return true;
}

static char** prepare_argv(int argc,char**argv,int*out_argc){
	char**prepared=calloc((size_t)argc*2+1,sizeof(*prepared));
	bool parsing=true;
	int count=1;
	if(!prepared)return NULL;
	prepared[0]=argv[0];
	for(int i=1;i<argc;i++){
		if(parsing&&option_end(argv[i]))parsing=false;
		if(parsing&&!strcmp(argv[i],"-")){prepared[count++]="-a";continue;}
		if(parsing&&decimal_option(argv[i])){
			prepared[count++]="-n";
			prepared[count++]=argv[i]+1;
			continue;
		}
		prepared[count++]=argv[i];
	}
	*out_argc=count;
	return prepared;
}

int strings_main(int argc,char**argv){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},
		{"bytes",required_argument,NULL,'n'},
		{"encoding",required_argument,NULL,'e'},
		{"include-all-whitespace",no_argument,NULL,'w'},
		{"output-separator",required_argument,NULL,'s'},
		{"print-file-name",no_argument,NULL,'f'},
		{"radix",required_argument,NULL,'t'},
		{NULL,0,NULL,0},
	};
	strings_options options={.minimum=4,.separator="\n",.encoding='s'};
	char**arguments;
	int argument_count,option,status=0;
	arguments=prepare_argv(argc,argv,&argument_count);
	if(!arguments){perror_msg(NULL);return 1;}
	optind=0;
	while((option=getopt_long(
		argument_count,arguments,"ae:fn:os:t:w",long_options,NULL
	))!=-1)
		switch(option){
			case 'a':break;
			case 'e':
				if(optarg[1]||!strchr("sSblBL",optarg[0])){
					error_msg("invalid encoding '%s'",optarg);goto fail;
				}
				options.encoding=optarg[0];break;
			case 'f':options.filename=true;break;
			case 'n':if(strings_number(optarg,&options.minimum)<0)goto fail;break;
			case 'o':options.radix='o';break;
			case 's':options.separator=optarg;break;
			case 't':
				if(optarg[1]||(optarg[0]!='o'&&optarg[0]!='d'&&optarg[0]!='x')){
					error_msg("invalid radix '%s'",optarg);goto fail;
				}
				options.radix=optarg[0];break;
			case 'w':options.all_whitespace=true;break;
			default:goto fail;
		}
	if(!arguments[optind]){
		int result=strings_file(NULL,&options);
		if(result<0)perror_msg(result==-2?"standard output":NULL);
		free(arguments);
		return result<0?1:0;
	}
	for(;arguments[optind];optind++){
		int result=strings_file(arguments[optind],&options);
		if(result<0){
			perror_msg(result==-2?"standard output":arguments[optind]);status=1;
			if(result==-2)break;
		}
	}
	free(arguments);
	return status;
	fail:
	free(arguments);
	return 1;
}

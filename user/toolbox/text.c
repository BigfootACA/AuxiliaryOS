/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct range_options{
	bool bytes;
	bool from_start;
	bool all_but_last;
	unsigned long long count;
}range_options;

static int parse_range_value(const char*arg,range_options*options,bool head){
	const char*p=arg;
	if(*p=='+'){options->from_start=true;p++;}
	else if(*p=='-'){
		if(head)options->all_but_last=true;
		p++;
	}
	if(!parse_ull(p,&options->count,10)){
		error_msg("invalid number of %s: '%s'",options->bytes?"bytes":"lines",arg);
		return -1;
	}
	return 0;
}

static int parse_range(int argc,char**argv,int*index,range_options*options,bool head){
	int i=1;
	options->count=10;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		if(option_end(argv[i])){i++;break;}
		if((!strcmp(argv[i],"-n")||!strcmp(argv[i],"-c"))&&i+1<argc){
			options->bytes=argv[i][1]=='c';
			options->from_start=options->all_but_last=false;
			if(parse_range_value(argv[i+1],options,head)<0)return -1;
			i+=2;continue;
		}
		if(isdigit((unsigned char)argv[i][1])){
			options->bytes=false;
			options->from_start=options->all_but_last=false;
			if(parse_range_value(argv[i]+1,options,head)<0)return -1;
			i++;continue;
		}
		break;
	}
	*index=i;
	return 0;
}

static size_t line_offset(const char*buf,size_t len,unsigned long long line){
	size_t i=0;
	if(line<=1)return 0;
	while(i<len){
		if(buf[i++]=='\n'&&--line==1)return i;
	}
	return len;
}

static size_t tail_offset(const char*buf,size_t len,unsigned long long lines){
	size_t i=len;
	if(lines==0)return len;
	if(i&&buf[i-1]=='\n')i--;
	while(i>0){
		i--;
		if(buf[i]=='\n'&&--lines==0)return i+1;
	}
	return 0;
}

static void head_range(const char*buf,size_t len,const range_options*options){
	size_t start=0,end=len,i;
	if(options->bytes){
		if(options->from_start)start=MIN(len,options->count?options->count-1:0);
		else if(options->all_but_last)end=options->count>len?0:len-(size_t)options->count;
		else end=MIN(len,(size_t)options->count);
	}else if(options->from_start)start=line_offset(buf,len,options->count);
	else if(options->all_but_last){
		end=tail_offset(buf,len,options->count);
	}else{
		unsigned long long left=options->count;
		end=0;
		for(i=0;i<len&&left;i++)if(buf[i]=='\n')left--,end=i+1;
		if(left)end=len;
	}
	if(end>start)full_write(1,buf+start,end-start);
}

static void tail_range(const char*buf,size_t len,const range_options*options){
	size_t start;
	if(options->bytes){
		if(options->from_start)start=MIN(len,options->count?options->count-1:0);
		else start=options->count>len?0:len-(size_t)options->count;
	}else if(options->from_start)start=line_offset(buf,len,options->count);
	else start=tail_offset(buf,len,options->count);
	if(start<len)full_write(1,buf+start,len-start);
}

static int range_main(int argc,char**argv,bool head){
	range_options options={0};
	int i,status=0,files;
	if(parse_range(argc,argv,&i,&options,head)<0)return 1;
	files=argc-i;
	if(!files){
		char*buf;
		size_t len;
		buf=read_all(NULL,&len);
		if(!buf){perror_msg(NULL);return 1;}
		if(head)head_range(buf,len,&options);else tail_range(buf,len,&options);
		free(buf);
		return 0;
	}
	for(;i<argc;i++){
		char*buf;
		size_t len;
		if(files>1)printf("%s==> %s <==\n",i==argc-files?"":"\n",!strcmp(argv[i],"-")?"standard input":argv[i]);
		buf=read_all(argv[i],&len);
		if(!buf){perror_msg(argv[i]);status=1;continue;}
		if(head)head_range(buf,len,&options);else tail_range(buf,len,&options);
		free(buf);
	}
	return status;
}

int head_main(int argc,char**argv){
	return range_main(argc,argv,true);
}

int tail_main(int argc,char**argv){
	return range_main(argc,argv,false);
}

typedef struct counts{
	unsigned long long lines;
	unsigned long long words;
	unsigned long long bytes;
}counts;

static int count_file(const char*path,counts*out){
	char*buf;
	size_t len,i;
	bool word=false;
	memset(out,0,sizeof(*out));
	buf=read_all(path,&len);
	if(!buf)return -1;
	out->bytes=len;
	for(i=0;i<len;i++){
		if(buf[i]=='\n')out->lines++;
		if(isspace((unsigned char)buf[i]))word=false;
		else if(!word){out->words++;word=true;}
	}
	free(buf);
	return 0;
}

static void print_counts(const counts*c,bool lines,bool words,bool bytes,const char*name){
	int columns=(lines?1:0)+(words?1:0)+(bytes?1:0);
	if(lines)printf(columns>1?"%9llu":"%llu",c->lines);
	if(words)printf(columns>1?"%9llu":"%llu",c->words);
	if(bytes)printf(columns>1?"%9llu":"%llu",c->bytes);
	if(name)printf(" %s",name);
	put("\n");
}

int wc_main(int argc,char**argv){
	bool lines=false,words=false,bytes=false,selected=false;
	counts total={0};
	int i=1,status=0,files;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int j;
		if(option_end(argv[i])){i++;break;}
		for(j=1;argv[i][j];j++){
			if(argv[i][j]=='l')lines=selected=true;
			else if(argv[i][j]=='w')words=selected=true;
			else if(argv[i][j]=='c'||argv[i][j]=='m')bytes=selected=true;
			else{error_msg("invalid option -- '%c'",argv[i][j]);return 1;}
		}
		i++;
	}
	if(!selected)lines=words=bytes=true;
	files=argc-i;
	if(!files){
		counts c;
		if(count_file(NULL,&c)<0){perror_msg(NULL);return 1;}
		print_counts(&c,lines,words,bytes,NULL);
		return 0;
	}
	for(;i<argc;i++){
		counts c;
		if(count_file(argv[i],&c)<0){perror_msg(argv[i]);status=1;continue;}
		print_counts(&c,lines,words,bytes,argv[i]);
		total.lines+=c.lines;total.words+=c.words;total.bytes+=c.bytes;
	}
	if(files>1)print_counts(&total,lines,words,bytes,"total");
	return status;
}

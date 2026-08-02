/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>

typedef struct range_options{
	bool bytes;
	bool from_start;
	bool all_but_last;
	int headers;
	char delimiter;
	unsigned long long count;
}range_options;

static bool range_quantity(const char*text,unsigned long long*out){
	static const char prefixes[]="KMGTPEZYRQ";
	const unsigned long long maximum=~0ULL;
	char*end;
	unsigned long long value,factor=1;
	const char*prefix;
	unsigned power=0;
	if(!text||!isdigit((unsigned char)*text))return false;
	errno=0;
	value=strtoull(text,&end,10);
	if(errno)return false;
	if(!*end){*out=value;return true;}
	if(!strcmp(end,"b"))factor=512;
	else if(!strcmp(end,"kB"))factor=1000;
	else{
		prefix=strchr(prefixes,*end);
		if(!prefix)return false;
		power=(unsigned)(prefix-prefixes)+1;
		if(!end[1])factor=1024;
		else if(!strcmp(end+1,"B"))factor=1000;
		else if(!strcmp(end+1,"iB"))factor=1024;
		else return false;
		for(unsigned at=1;at<power;at++){
			if(factor>maximum/(end[1]=='B'?1000:1024))return false;
			factor*=end[1]=='B'?1000:1024;
		}
	}
	if(value>maximum/factor)return false;
	*out=value*factor;
	return true;
}

static int parse_range_value(const char*arg,range_options*options,bool head){
	const char*p=arg;
	if(*p=='+'){options->from_start=true;p++;}
	else if(*p=='-'){
		if(head)options->all_but_last=true;
		p++;
	}
	if(!range_quantity(p,&options->count)){
		error_msg("invalid number of %s: '%s'",options->bytes?"bytes":"lines",arg);
		return -1;
	}
	return 0;
}

static int parse_range(
	int argc,char**argv,range_options*options,bool head,char**files,size_t*file_count
){
	bool parsing=true;
	int i;
	options->count=10;
	options->delimiter='\n';
	for(i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){files[(*file_count)++]=arg;continue;}
		if(isdigit((unsigned char)arg[1])){
			options->bytes=false;
			options->from_start=options->all_but_last=false;
			if(parse_range_value(arg+1,options,head)<0)return -1;
			continue;
		}
		for(int at=1;arg[at];at++){
			const char*value;
			if(arg[at]=='q'){options->headers=-1;continue;}
			if(arg[at]=='v'){options->headers=1;continue;}
			if(arg[at]=='z'){options->delimiter='\0';continue;}
			if(arg[at]!='n'&&arg[at]!='c'){
				error_msg("invalid option -- '%c'",arg[at]);return -1;
			}
			options->bytes=arg[at]=='c';
			options->from_start=options->all_but_last=false;
			if(arg[at+1])value=arg+at+1;
			else if(++i<argc)value=argv[i];
			else{error_msg("option requires an argument -- '%c'",arg[at]);return -1;}
			if(parse_range_value(value,options,head)<0)return -1;
			break;
		}
	}
	return 0;
}

static size_t line_offset(
	const char*buf,size_t len,unsigned long long line,char delimiter
){
	size_t i=0;
	if(line<=1)return 0;
	while(i<len){
		if(buf[i++]==delimiter&&--line==1)return i;
	}
	return len;
}

static size_t tail_offset(
	const char*buf,size_t len,unsigned long long lines,char delimiter
){
	size_t i=len;
	if(lines==0)return len;
	if(i&&buf[i-1]==delimiter)i--;
	while(i>0){
		i--;
		if(buf[i]==delimiter&&--lines==0)return i+1;
	}
	return 0;
}

static int head_range(const char*buf,size_t len,const range_options*options){
	size_t start=0,end=len,i;
	if(options->bytes){
		if(options->from_start)start=MIN(len,options->count?options->count-1:0);
		else if(options->all_but_last)end=options->count>len?0:len-(size_t)options->count;
		else end=MIN(len,(size_t)options->count);
	}else if(options->from_start)
		start=line_offset(buf,len,options->count,options->delimiter);
	else if(options->all_but_last){
		end=tail_offset(buf,len,options->count,options->delimiter);
	}else{
		unsigned long long left=options->count;
		end=0;
		for(i=0;i<len&&left;i++)if(buf[i]==options->delimiter)left--,end=i+1;
		if(left)end=len;
	}
	return end>start?full_write(1,buf+start,end-start):0;
}

static int tail_range(const char*buf,size_t len,const range_options*options){
	size_t start;
	if(options->bytes){
		if(options->from_start)start=MIN(len,options->count?options->count-1:0);
		else start=options->count>len?0:len-(size_t)options->count;
	}else if(options->from_start)
		start=line_offset(buf,len,options->count,options->delimiter);
	else start=tail_offset(buf,len,options->count,options->delimiter);
	return start<len?full_write(1,buf+start,len-start):0;
}

static int range_main(int argc,char**argv,bool head){
	range_options options={0};
	char**files;
	size_t count=0;
	int status=0;
	if(!(files=calloc((size_t)argc+1,sizeof(*files)))){perror_msg(NULL);return 1;}
	if(parse_range(argc,argv,&options,head,files,&count)<0){free(files);return 1;}
	if(!count)files[count++]=NULL;
	for(size_t at=0;at<count;at++){
		char*buf;
		size_t len;
		const char*path=files[at];
		if(options.headers>0||(options.headers==0&&count>1))
			if(printf("%s==> %s <==\n",at?"\n":"",
			   !path||!strcmp(path,"-")?"standard input":path)<0){status=1;break;}
		buf=read_all(path,&len);
		if(!buf){perror_msg(path);status=1;continue;}
		if((head?head_range(buf,len,&options):tail_range(buf,len,&options))<0){
			perror_msg(path);status=1;
		}
		free(buf);
	}
	free(files);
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

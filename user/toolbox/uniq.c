/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>

typedef struct uniq_options{
	bool count,duplicates,unique,ignore_case,zero;
	size_t skip_fields,skip_chars,width;
	bool limited;
}uniq_options;

static bool number_arg(const char*text,size_t*out){
	unsigned long long value;
	if(!parse_ull(text,&value,10)||value>(unsigned long long)SIZE_MAX)return false;
	*out=(size_t)value;
	return true;
}

static const char*uniq_value(
	int argc,char**argv,int*i,const char*arg,int option
){
	if(arg[option+1])return arg+option+1;
	if(*i+1>=argc)return NULL;
	return argv[++*i];
}

static int parse_uniq(int argc,char**argv,int*at,uniq_options*o){
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i];
		int j;
		if(option_end(arg)){i++;break;}
		for(j=1;arg[j];j++){
			const char*value;
			if(arg[j]=='c')o->count=true;
			else if(arg[j]=='d')o->duplicates=true;
			else if(arg[j]=='u')o->unique=true;
			else if(arg[j]=='i')o->ignore_case=true;
			else if(arg[j]=='z')o->zero=true;
			else if(arg[j]=='f'||arg[j]=='s'||arg[j]=='w'){
				value=uniq_value(argc,argv,&i,arg,j);
				if(!value){
					error_msg("option requires an argument -- '%c'",arg[j]);
					return -1;
				}
				if(!number_arg(value,arg[j]=='f'?&o->skip_fields:
				   arg[j]=='s'?&o->skip_chars:&o->width)){
					error_msg("invalid number '%s'",value);
					return -1;
				}
				if(arg[j]=='w')o->limited=true;
				break;
			}
			else{error_msg("invalid option -- '%c'",arg[j]);return -1;}
		}
		i++;
	}
	*at=i;
	return 0;
}

static size_t comparison_start(const char*line,size_t len,const uniq_options*o){
	size_t at=0,fields=o->skip_fields;
	while(fields--&&at<len){
		while(at<len&&(line[at]==' '||line[at]=='\t'))at++;
		while(at<len&&line[at]!=' '&&line[at]!='\t')at++;
	}
	return at+MIN(o->skip_chars,len-at);
}

static bool records_equal(
	const char*a,size_t alen,const char*b,size_t blen,const uniq_options*o
){
	size_t ai=comparison_start(a,alen,o),bi=comparison_start(b,blen,o),i;
	size_t an=alen-ai,bn=blen-bi,n=o->limited?MIN(o->width,MIN(an,bn)):MIN(an,bn);
	for(i=0;i<n;i++){
		unsigned char ac=(unsigned char)a[ai+i],bc=(unsigned char)b[bi+i];
		if(o->ignore_case)ac=(unsigned char)tolower(ac),bc=(unsigned char)tolower(bc);
		if(ac!=bc)return false;
	}
	if(o->limited&&(n==o->width))return true;
	return an==bn;
}

static int emit_record(
	int fd,const char*line,size_t len,unsigned long long count,const uniq_options*o
){
	char prefix[32];
	int n;
	bool show=(!o->duplicates&&!o->unique)||
		(o->duplicates&&!o->unique&&count>1)||
		(o->unique&&!o->duplicates&&count==1);
	if(!show)return 0;
	if(o->count){
		n=(int)snprintf(prefix,sizeof(prefix),"%7llu ",count);
		if(n<0||full_write(fd,prefix,(size_t)n)<0)return -1;
	}
	if(len&&full_write(fd,line,len)<0)return -1;
	return full_write(fd,o->zero?"\0":"\n",1);
}

int uniq_main(int argc,char**argv){
	uniq_options options={0};
	char*buf;
	const char*input=NULL,*output=NULL;
	size_t len,at=0,start=0,previous=0,previous_len=0;
	unsigned long long count=0;
	int i,out=1,status=0;
	char separator;
	if(parse_uniq(argc,argv,&i,&options)<0)return 1;
	if(argc-i>2){error_msg("extra operand '%s'",argv[i+2]);return 1;}
	if(i<argc)input=argv[i++];
	if(i<argc)output=argv[i];
	if(!(buf=read_all(input,&len))){perror_msg(input);return 1;}
	if(output&&strcmp(output,"-")){
		out=open(output,O_WRONLY|O_CREAT|O_TRUNC,0666);
		if(out<0){perror_msg(output);free(buf);return 1;}
	}
	separator=options.zero?'\0':'\n';
	while(at<=len){
		if(at<len&&buf[at]!=separator){at++;continue;}
		if(at==len&&start==len)break;
		if(!count){previous=start;previous_len=at-start;count=1;}
		else if(records_equal(buf+previous,previous_len,buf+start,at-start,&options))count++;
		else{
			if(emit_record(out,buf+previous,previous_len,count,&options)<0){status=1;break;}
			previous=start;previous_len=at-start;count=1;
		}
		start=++at;
	}
	if(!status&&count&&emit_record(out,buf+previous,previous_len,count,&options)<0)status=1;
	if(status)perror_msg(output);
	if(out!=1&&close(out)<0&&!status){perror_msg(output);status=1;}
	free(buf);
	return status;
}

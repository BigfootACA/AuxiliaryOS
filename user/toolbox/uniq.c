/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>

typedef enum uniq_group_method{
	UNIQ_GROUP_NONE,
	UNIQ_GROUP_PREPEND,
	UNIQ_GROUP_SEPARATE,
	UNIQ_GROUP_APPEND,
	UNIQ_GROUP_BOTH,
}uniq_group_method;

typedef struct uniq_options{
	bool count,duplicates,all_repeated,unique,ignore_case,zero,group;
	uniq_group_method method;
	size_t skip_fields,skip_chars,width;
	bool limited;
}uniq_options;

typedef struct uniq_record{
	size_t start,length;
}uniq_record;

static bool number_arg(const char*text,size_t*out){
	unsigned long long value;
	if(!parse_ull(text,&value,10)||value>(unsigned long long)SIZE_MAX)return false;
	*out=(size_t)value;
	return true;
}

static int parse_uniq(int argc,char**argv,int*at,uniq_options*o){
	static const struct option long_options[]={
		{"all-repeated",optional_argument,NULL,256},
		{"group",optional_argument,NULL,257},
		{NULL,0,NULL,0},
	};
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"cDdf:is:uw:z",long_options,NULL))!=-1){
		size_t*number=NULL;
		switch(option){
			case 'c':o->count=true;break;
			case 'D':o->duplicates=o->all_repeated=true;o->method=UNIQ_GROUP_NONE;break;
			case 'd':o->duplicates=true;break;
			case 'f':number=&o->skip_fields;break;
			case 'i':o->ignore_case=true;break;
			case 's':number=&o->skip_chars;break;
			case 'u':o->unique=true;break;
			case 'w':number=&o->width;o->limited=true;break;
			case 'z':o->zero=true;break;
			case 256:
				o->duplicates=o->all_repeated=true;
				if(!optarg||!strcmp(optarg,"none"))o->method=UNIQ_GROUP_NONE;
				else if(!strcmp(optarg,"prepend"))o->method=UNIQ_GROUP_PREPEND;
				else if(!strcmp(optarg,"separate"))o->method=UNIQ_GROUP_SEPARATE;
				else{error_msg("invalid all-repeated method '%s'",optarg);return -1;}
				break;
			case 257:
				o->group=true;
				if(!optarg||!strcmp(optarg,"separate"))o->method=UNIQ_GROUP_SEPARATE;
				else if(!strcmp(optarg,"prepend"))o->method=UNIQ_GROUP_PREPEND;
				else if(!strcmp(optarg,"append"))o->method=UNIQ_GROUP_APPEND;
				else if(!strcmp(optarg,"both"))o->method=UNIQ_GROUP_BOTH;
				else{error_msg("invalid group method '%s'",optarg);return -1;}
				break;
			default:return -1;
		}
		if(number&&!number_arg(optarg,number)){
			error_msg("invalid number '%s'",optarg);return -1;
		}
	}
	if(o->group&&(o->count||o->duplicates||o->all_repeated||o->unique)){
		error_msg("--group cannot be combined with output selection options");return -1;
	}
	if(o->count&&o->all_repeated){
		error_msg("counting all repeated lines is meaningless");return -1;
	}
	*at=optind;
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

static int emit_one(int fd,const char*line,size_t len,const uniq_options*o){
	if(len&&full_write(fd,line,len)<0)return -1;
	return full_write(fd,o->zero?"\0":"\n",1);
}

static bool group_selected(size_t count,const uniq_options*o){
	if(o->group)return true;
	if(o->duplicates&&!o->unique)return count>1;
	if(o->unique&&!o->duplicates)return count==1;
	if(o->duplicates&&o->unique)return false;
	return true;
}

static int emit_group(
	int fd,const char*buf,const uniq_record*records,size_t first,size_t count,
	const uniq_options*o,bool emitted
){
	char prefix[32];
	int n;
	if(!group_selected(count,o))return 0;
	if((o->group||o->all_repeated)&&
	   ((emitted&&o->method!=UNIQ_GROUP_NONE)||
	    (!emitted&&(o->method==UNIQ_GROUP_PREPEND||o->method==UNIQ_GROUP_BOTH))))
		if(emit_one(fd,"",0,o)<0)return -1;
	if(o->count){
		n=(int)snprintf(prefix,sizeof(prefix),"%7zu ",count);
		if(n<0||full_write(fd,prefix,(size_t)n)<0)return -1;
	}
	if(o->all_repeated||o->group){
		for(size_t i=0;i<count;i++)if(emit_one(
			fd,buf+records[first+i].start,records[first+i].length,o
		)<0)return -1;
		return 0;
	}
	return emit_one(fd,buf+records[first].start,records[first].length,o);
}

int uniq_main(int argc,char**argv){
	uniq_options options={0};
	char*buf;
	uniq_record*records=NULL;
	const char*input=NULL,*output=NULL;
	size_t len,at=0,start=0,record_count=0,capacity=0,first,next;
	int i,out=1,status=0;
	char separator;
	bool emitted=false;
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
		if(record_count==capacity){
			uniq_record*next_records;
			capacity=capacity?capacity*2:32;
			if(capacity<record_count||capacity>SIZE_MAX/sizeof(*records)||
			   !(next_records=realloc(records,capacity*sizeof(*records)))){
				errno=ENOMEM;status=1;break;
			}
			records=next_records;
		}
		records[record_count++]=(uniq_record){start,at-start};
		start=++at;
	}
	for(first=0;!status&&first<record_count;first=next){
		for(next=first+1;next<record_count&&records_equal(
			buf+records[first].start,records[first].length,
			buf+records[next].start,records[next].length,&options
		);next++);
		if(emit_group(out,buf,records,first,next-first,&options,emitted)<0)status=1;
		else if(group_selected(next-first,&options))emitted=true;
	}
	if(!status&&emitted&&(options.method==UNIQ_GROUP_APPEND||
	   options.method==UNIQ_GROUP_BOTH)&&emit_one(out,"",0,&options)<0)status=1;
	if(status)perror_msg(output);
	if(out!=1&&close(out)<0&&!status){perror_msg(output);status=1;}
	free(buf);
	free(records);
	return status;
}

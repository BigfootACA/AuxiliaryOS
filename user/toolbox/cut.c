/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>

typedef struct cut_range{
	size_t first,last;
}cut_range;

typedef struct cut_options{
	cut_range*ranges;
	size_t count,capacity;
	char delimiter;
	bool fields,suppress;
}cut_options;

static int add_range(cut_options*o,size_t first,size_t last){
	cut_range*ranges;
	size_t capacity;
	if(first==0||last<first)return -1;
	if(o->count==o->capacity){
		capacity=o->capacity?o->capacity*2:16;
		if(capacity<o->capacity||capacity>SIZE_MAX/sizeof(*ranges))return -1;
		ranges=realloc(o->ranges,capacity*sizeof(*ranges));
		if(!ranges)return -1;
		o->ranges=ranges;
		o->capacity=capacity;
	}
	o->ranges[o->count++]=(cut_range){first,last};
	return 0;
}

static int parse_list(cut_options*o,const char*list){
	const char*p=list;
	while(*p){
		unsigned long long first=0,last=0;
		char*end;
		bool open_first=false;
		if(*p=='-'){
			open_first=true,first=1,p++;
			if(*p<'0'||*p>'9')return -1;
			errno=0;
			last=strtoull(p,&end,10);
			if(errno||end==p||last>(unsigned long long)SIZE_MAX)return -1;
			p=end;
		}
		else{
			if(*p<'0'||*p>'9')return -1;
			errno=0;
			first=strtoull(p,&end,10);
			if(errno||end==p||first==0||first>(unsigned long long)SIZE_MAX)return -1;
			p=end;
		}
		if(!open_first&&*p=='-'){
			p++;
			if(!*p||*p==',')last=SIZE_MAX;
			else{
				if(*p<'0'||*p>'9')return -1;
				errno=0;
				last=strtoull(p,&end,10);
				if(errno||end==p||last>(unsigned long long)SIZE_MAX)return -1;
				p=end;
			}
		}else if(!open_first)last=first;
		if(add_range(o,(size_t)first,(size_t)last)<0)return -1;
		if(!*p)break;
		if(*p++!=','||!*p)return -1;
	}
	return o->count?0:-1;
}

static bool selected(const cut_options*o,size_t position){
	size_t i;
	for(i=0;i<o->count;i++)
		if(position>=o->ranges[i].first&&position<=o->ranges[i].last)return true;
	return false;
}

static int cut_bytes(const cut_options*o,const char*line,size_t len){
	size_t i;
	for(i=0;i<len;i++)if(selected(o,i+1)&&full_write(1,line+i,1)<0)return -1;
	return full_write(1,"\n",1);
}

static int cut_fields(const cut_options*o,const char*line,size_t len){
	size_t i,start=0,field=1;
	bool has_delimiter=false,wrote=false;
	for(i=0;i<len;i++)if(line[i]==o->delimiter){has_delimiter=true;break;}
	if(!has_delimiter){
		if(o->suppress)return 0;
		if(full_write(1,line,len)<0)return -1;
		return full_write(1,"\n",1);
	}
	for(i=0;i<=len;i++)if(i==len||line[i]==o->delimiter){
		if(selected(o,field)){
			if(wrote&&full_write(1,&o->delimiter,1)<0)return -1;
			if(i>start&&full_write(1,line+start,i-start)<0)return -1;
			wrote=true;
		}
		field++;
		start=i+1;
	}
	return full_write(1,"\n",1);
}

static int cut_buffer(const cut_options*o,const char*buf,size_t len){
	size_t start=0,i;
	for(i=0;i<=len;i++)if(i==len||buf[i]=='\n'){
		if(i==len&&start==len)break;
		if((o->fields?cut_fields(o,buf+start,i-start):
		   cut_bytes(o,buf+start,i-start))<0)return -1;
		start=i+1;
	}
	return 0;
}

int cut_main(int argc,char**argv){
	cut_options options={.delimiter='\t'};
	const char*list=NULL;
	bool delimiter_set=false;
	int i=1,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*arg=argv[i],*option,*value;
		if(option_end(arg)){i++;break;}
		for(option=arg+1;*option;option++){
			if(*option=='s')options.suppress=true;
			else if(*option=='n'){}
			else if(*option=='b'||*option=='c'||*option=='f'||*option=='d'){
				if(option[1])value=option+1;
				else if(i+1<argc)value=argv[++i];
				else{
					error_msg("option requires an argument -- '%c'",*option);
					status=1;
					goto out;
				}
				if(*option=='d'){
					if(strlen(value)!=1){
						error_msg("delimiter must be a single character");
						status=1;
						goto out;
					}
					options.delimiter=*value;
					delimiter_set=true;
				}else{
					if(list){
						error_msg("only one type of list may be specified");
						status=1;
						goto out;
					}
					list=value;
					options.fields=*option=='f';
				}
				break;
			}else{
				error_msg("invalid option -- '%c'",*option);
				status=1;
				goto out;
			}
		}
		i++;
	}
	if(!list){
		error_msg("you must specify a list of bytes, characters, or fields");
		status=1;
		goto out;
	}
	if(parse_list(&options,list)<0){
		error_msg("invalid byte or field list '%s'",list);
		status=1;
		goto out;
	}
	if(delimiter_set&&!options.fields){
		error_msg("an input delimiter may be specified only when operating on fields");
		status=1;
		goto out;
	}
	if(options.suppress&&!options.fields){
		error_msg("suppressing lines is only meaningful for fields");
		status=1;
		goto out;
	}
	if(i==argc){
		char*buf;size_t len;
		if(!(buf=read_all(NULL,&len))){perror_msg(NULL);status=1;goto out;}
		status=cut_buffer(&options,buf,len)<0;
		free(buf);
		if(status)perror_msg(NULL);
		goto out;
	}
	for(;i<argc;i++){
		char*buf;size_t len;
		if(!(buf=read_all(argv[i],&len))){perror_msg(argv[i]);status=1;continue;}
		if(cut_buffer(&options,buf,len)<0){perror_msg(NULL);status=1;free(buf);break;}
		free(buf);
	}
out:
	free(options.ranges);
	return status;
}

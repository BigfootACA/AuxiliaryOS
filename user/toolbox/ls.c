/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ls.h"
#include<getopt.h>
#include<limits.h>

typedef struct name_list{
	char**items;
	size_t count;
	size_t capacity;
}name_list;

static int names_add(name_list*list,const char*name){
	char*copy;
	if(list->count==list->capacity){
		char**items;
		size_t capacity=list->capacity?list->capacity*2:16;
		if(capacity<list->capacity||capacity>SIZE_MAX/sizeof(*items)){
			errno=ENOMEM;return -1;
		}
		items=realloc(list->items,capacity*sizeof(*items));
		if(!items){errno=ENOMEM;return -1;}
		list->items=items;
		list->capacity=capacity;
	}
	if(!(copy=strdup(name))){errno=ENOMEM;return -1;}
	list->items[list->count++]=copy;
	return 0;
}

static void names_sort(name_list*list){
	size_t i;
	for(i=1;i<list->count;i++){
		char*item=list->items[i];
		size_t at=i;
		while(at>0&&strcmp(list->items[at-1],item)>0){
			list->items[at]=list->items[at-1];
			at--;
		}
		list->items[at]=item;
	}
}

static void names_free(name_list*list){
	size_t i;
	for(i=0;i<list->count;i++)free(list->items[i]);
	free(list->items);
}

static int read_names(int fd,name_list*names,const ls_options*options){
	char buf[2048];
	ssize_t n,off;
	if(options->all){
		if(names_add(names,".")<0||names_add(names,"..")<0)return -1;
	}
	while((n=getdents64(fd,buf,sizeof(buf)))>0){
		for(off=0;off<n;){
			struct linux_dirent64*d=(void*)(buf+off);
			off+=d->reclen;
			if(!strcmp(d->name,".")||!strcmp(d->name,".."))continue;
			if(d->name[0]=='.'&&!options->all&&!options->almost_all)continue;
			if(names_add(names,d->name)<0)return -1;
		}
	}
	return n<0?-1:0;
}

static int list_directory(const char*path,const ls_options*options){
	name_list names={0};
	int fd=open(path,O_RDONLY|O_DIRECTORY),status=0;
	size_t i;
	if(fd<0)return -1;
	if(read_names(fd,&names,options)<0){close(fd);names_free(&names);return -1;}
	close(fd);
	names_sort(&names);
	if(options->format==LS_FORMAT_LONG){
		unsigned long long blocks=0;
		for(i=0;i<names.count;i++){
			char full[2048];
			struct stat st;
			if(!strcmp(names.items[i],".")||!strcmp(names.items[i],".."))continue;
			if(join_path(full,sizeof(full),path,names.items[i])==0&&lstat(full,&st)==0)
				blocks+=(unsigned long long)st.st_blocks;
		}
		if(printf("total %llu\n",(blocks+1)/2)<0)status=1;
	}
	if(!status){
		int result=ls_print_names(path,names.items,names.count,options);
		if(result<0){perror_msg(NULL);status=1;}
		else status=result;
	}
	names_free(&names);
	return status;
}

static int set_format(ls_options*options,const char*value){
	if(!strcmp(value,"single-column"))options->format=LS_FORMAT_SINGLE;
	else if(!strcmp(value,"vertical"))options->format=LS_FORMAT_VERTICAL;
	else if(!strcmp(value,"horizontal")||!strcmp(value,"across"))
		options->format=LS_FORMAT_HORIZONTAL;
	else if(!strcmp(value,"long")||!strcmp(value,"verbose"))
		options->format=LS_FORMAT_LONG;
	else{error_msg("invalid format '%s'",value);return -1;}
	return 0;
}

static int set_width(ls_options*options,const char*value){
	unsigned long long width;
	if(!parse_ull(value,&width,10)||width>(unsigned long long)SIZE_MAX){
		error_msg("invalid width '%s'",value);return -1;
	}
	options->width=(size_t)width;
	options->width_set=true;
	return 0;
}

static int parse_options(int argc,char**argv,int*index,ls_options*options){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},
		{"almost-all",no_argument,NULL,'A'},
		{"directory",no_argument,NULL,'d'},
		{"classify",optional_argument,NULL,'F'},
		{"format",required_argument,NULL,256},
		{"width",required_argument,NULL,'w'},
		{NULL,0,NULL,0},
	};
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"AaCdlFw:x1",long_options,NULL))!=-1)
		switch(option){
			case 'a':options->all=true;options->almost_all=false;break;
			case 'A':options->almost_all=true;options->all=false;break;
			case 'l':options->format=LS_FORMAT_LONG;break;
			case 'd':options->directory=true;break;
			case 'F':
				if(!optarg||!strcmp(optarg,"always"))options->classify=true;
				else if(!strcmp(optarg,"never"))options->classify=false;
				else if(!strcmp(optarg,"auto"))options->classify=isatty(1);
				else{
					error_msg("invalid argument '%s' for '--classify'",optarg);
					return -1;
				}
				break;
			case 'C':options->format=LS_FORMAT_VERTICAL;break;
			case 'x':options->format=LS_FORMAT_HORIZONTAL;break;
			case '1':
				if(options->format!=LS_FORMAT_LONG)options->format=LS_FORMAT_SINGLE;
				break;
			case 'w':if(set_width(options,optarg)<0)return -1;break;
			case 256:if(set_format(options,optarg)<0)return -1;break;
			default:return -1;
		}
	*index=optind;
	return 0;
}

int ls_main(int argc,char**argv){
	ls_options options={.format=LS_FORMAT_VERTICAL};
	char*default_paths[]={"."};
	char**paths,**files=NULL;
	bool*directories=NULL,*valid=NULL,printed=false;
	size_t file_count=0;
	int i,status=0,operands,index;
	if(parse_options(argc,argv,&i,&options)<0)return 1;
	operands=argc-i;
	if(!operands){paths=default_paths;operands=1;}
	else paths=argv+i;
	if(!(directories=calloc((size_t)operands,sizeof(*directories)))||
	   !(valid=calloc((size_t)operands,sizeof(*valid)))||
	   !(files=calloc((size_t)operands,sizeof(*files)))){
		free(directories);free(valid);free(files);perror_msg(NULL);return 1;
	}
	for(index=0;index<operands;index++){
		struct stat st;
		if(lstat(paths[index],&st)<0){perror_msg(paths[index]);status=1;continue;}
		valid[index]=true;
		directories[index]=S_ISDIR(st.st_mode)&&!options.directory;
		if(!directories[index])files[file_count++]=paths[index];
	}
	if(file_count){
		int result=ls_print_names(NULL,files,file_count,&options);
		if(result<0){perror_msg(NULL);status=1;}else status|=result;
		printed=true;
	}
	for(index=0;index<operands;index++)if(valid[index]&&directories[index]){
		int result;
		if(printed&&full_write(1,"\n",1)<0)status=1;
		if(operands>1)printf("%s:\n",paths[index]);
		result=list_directory(paths[index],&options);
		if(result<0){perror_msg(paths[index]);status=1;}
		else{status|=result;printed=true;}
	}
	free(directories);free(valid);free(files);
	return status;
}

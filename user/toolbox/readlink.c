/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

typedef enum canonical_mode{
	CANONICAL_NONE,
	CANONICAL_FINAL_MISSING,
	CANONICAL_EXISTING,
	CANONICAL_MISSING,
}canonical_mode;

typedef struct canonical_work{
	char pending[4096];
	char next[4096];
	char resolved[4096];
	char candidate[4096];
	char target[4096];
}canonical_work;

static void path_pop(char*path){
	size_t length=strlen(path);
	while(length>1&&path[length-1]=='/')path[--length]=0;
	while(length>1&&path[length-1]!='/')path[--length]=0;
	while(length>1&&path[length-1]=='/')path[--length]=0;
}

static int path_append(char*path,size_t size,const char*component){
	size_t length=strlen(path),component_length=strlen(component);
	bool slash=length>1;
	if(length+slash+component_length>=size){errno=ENAMETOOLONG;return -1;}
	if(slash)path[length++]='/';
	memcpy(path+length,component,component_length+1);
	return 0;
}

static int pending_replace(
	canonical_work*work,const char*target,const char*remaining
){
	int length=snprintf(
		work->next,sizeof(work->next),"%s%s%s",target,
		*target&&*remaining&&target[strlen(target)-1]!='/'?"/":"",remaining
	);
	if(length<0||(size_t)length>=sizeof(work->next)){
		errno=ENAMETOOLONG;return -1;
	}
	strlcpy(work->pending,work->next,sizeof(work->pending));
	return 0;
}

static int canonicalize_path(
	const char*path,canonical_mode mode,char**output,size_t*output_length
){
	canonical_work*work;
	size_t position=0;
	unsigned links=0;
	if(!path||!*path){errno=ENOENT;return -1;}
	if(!(work=calloc(1,sizeof(*work))))return -1;
	if(path[0]=='/')strlcpy(work->resolved,"/",sizeof(work->resolved));
	else if(!getcwd(work->resolved,sizeof(work->resolved)))goto fail;
	if(strlen(path)>=sizeof(work->pending)){errno=ENAMETOOLONG;goto fail;}
	strlcpy(work->pending,path,sizeof(work->pending));
	while(work->pending[position]){
		char component[256];
		struct stat st;
		ssize_t length;
		size_t start,component_length,rest;
		while(work->pending[position]=='/')position++;
		if(!work->pending[position])break;
		start=position;
		while(work->pending[position]&&work->pending[position]!='/')position++;
		component_length=position-start;
		if(component_length>=sizeof(component)){errno=ENAMETOOLONG;goto fail;}
		memcpy(component,work->pending+start,component_length);
		component[component_length]=0;
		rest=position;
		while(work->pending[rest]=='/')rest++;
		if(!strcmp(component,"."))continue;
		if(!strcmp(component,"..")){path_pop(work->resolved);continue;}
		strlcpy(work->candidate,work->resolved,sizeof(work->candidate));
		if(path_append(work->candidate,sizeof(work->candidate),component)<0)goto fail;
		if(lstat(work->candidate,&st)<0){
			if(mode==CANONICAL_MISSING&&(errno==ENOENT||errno==ENOTDIR)){
				strlcpy(work->resolved,work->candidate,sizeof(work->resolved));
				continue;
			}
			if(mode==CANONICAL_FINAL_MISSING&&errno==ENOENT&&
			   !work->pending[rest]){
				strlcpy(work->resolved,work->candidate,sizeof(work->resolved));
				break;
			}
			goto fail;
		}
		if(!S_ISLNK(st.st_mode)){
			strlcpy(work->resolved,work->candidate,sizeof(work->resolved));
			continue;
		}
		if(++links>40){errno=ELOOP;goto fail;}
		length=readlink(work->candidate,work->target,sizeof(work->target)-1);
		if(length<0)goto fail;
		work->target[length]=0;
		if(work->target[0]=='/')strlcpy(work->resolved,"/",sizeof(work->resolved));
		if(pending_replace(work,work->target,work->pending+rest)<0)goto fail;
		position=0;
	}
	if(!*work->resolved)strlcpy(work->resolved,"/",sizeof(work->resolved));
	*output=strdup(work->resolved);
	if(!*output)goto fail;
	*output_length=strlen(*output);
	free(work);
	return 0;
	fail:
	free(work);
	return -1;
}

int canonicalize_existing_path(
	const char*path,char**output,size_t*output_length
){
	return canonicalize_path(path,CANONICAL_EXISTING,output,output_length);
}

int canonicalize_final_path(
	const char*path,char**output,size_t*output_length
){
	return canonicalize_path(path,CANONICAL_FINAL_MISSING,output,output_length);
}

static int stored_target(const char*path,char**output,size_t*output_length){
	size_t capacity=256;
	char*buffer;
	if(!(buffer=malloc(capacity)))return -1;
	for(;;){
		ssize_t length=readlink(path,buffer,capacity);
		if(length<0){free(buffer);return -1;}
		if((size_t)length<capacity){
			*output=buffer;*output_length=(size_t)length;return 0;
		}
		if(capacity>=65536){free(buffer);errno=ENAMETOOLONG;return -1;}
		capacity*=2;
		{
			char*next=realloc(buffer,capacity);
			if(!next){free(buffer);return -1;}
			buffer=next;
		}
	}
}

int readlink_main(int argc,char**argv){
	canonical_mode mode=CANONICAL_NONE;
	bool delimiter=true,verbose=env_get(environ,"POSIXLY_CORRECT")!=NULL,zero=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"efmnqsvz",NULL,NULL))!=-1)switch(option){
		case 'e':mode=CANONICAL_EXISTING;break;
		case 'f':mode=CANONICAL_FINAL_MISSING;break;
		case 'm':mode=CANONICAL_MISSING;break;
		case 'n':delimiter=false;break;
		case 'q':case 's':verbose=false;break;
		case 'v':verbose=true;break;
		case 'z':zero=true;break;
		default:return 1;
	}
	if(optind==argc){error_msg("missing operand");return 1;}
	for(;optind<argc;optind++){
		char*result=NULL;
		size_t length=0;
		int error=mode==CANONICAL_NONE?
			stored_target(argv[optind],&result,&length):
			canonicalize_path(argv[optind],mode,&result,&length);
		if(error<0){if(verbose)perror_msg(argv[optind]);status=1;continue;}
		if(full_write(1,result,length)<0||
		   (delimiter&&full_write(1,zero?"\0":"\n",1)<0)){
			free(result);perror_msg(NULL);return 1;
		}
		free(result);
	}
	return status;
}

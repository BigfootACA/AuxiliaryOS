/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>

static bool parse_size(const char*text,off_t*out){
	unsigned long long value,multiplier=1,unit=1024;
	unsigned power=0;
	char*end;
	if(!text||!*text||*text=='-'||*text=='+')return false;
	errno=0;
	value=strtoull(text,&end,10);
	if(errno||end==text)return false;
	if(*end){
		switch(*end++){
			case 'k':
			case 'K':power=1;break;
			case 'M':power=2;break;
			case 'G':power=3;break;
			default:return false;
		}
		if(*end=='B'){
			unit=1000;
			end++;
		}
		if(*end)return false;
		while(power--){
			if(multiplier>UINT64_MAX/unit)return false;
			multiplier*=unit;
		}
	}
	if(value>(unsigned long long)INT64_MAX/multiplier)return false;
	*out=(off_t)(value*multiplier);
	return true;
}

int truncate_main(int argc,char**argv){
	const char*size_text=NULL;
	off_t size=0;
	bool no_create=false;
	int i=1,status=0;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		const char*opt=argv[i]+1;
		if(option_end(argv[i])){
			i++;
			break;
		}
		while(*opt){
			if(*opt=='c'){
				no_create=true;
				opt++;
				continue;
			}
			if(*opt=='s'){
				size_text=opt+1;
				if(!*size_text){
					if(++i>=argc){
						error_msg("option requires an argument -- 's'");
						return 1;
					}
					size_text=argv[i];
				}
				opt+=strlen(opt);
				continue;
			}
			error_msg("invalid option -- '%c'",*opt);
			return 1;
		}
		i++;
	}
	if(!size_text){
		error_msg("you must specify a size");
		return 1;
	}
	if(!parse_size(size_text,&size)){
		error_msg("invalid number '%s'",size_text);
		return 1;
	}
	if(i==argc){
		error_msg("missing file operand");
		return 1;
	}
	for(;i<argc;i++){
		int fd=open(argv[i],O_WRONLY|(no_create?0:O_CREAT),0666);
		if(fd<0){
			if(no_create&&errno==ENOENT)continue;
			perror_msg(argv[i]);
			status=1;
			continue;
		}
		if(ftruncate(fd,size)<0){
			int saved=errno;
			close(fd);
			errno=saved;
			perror_msg(argv[i]);
			status=1;
		}else if(close(fd)<0){
			perror_msg(argv[i]);
			status=1;
		}
	}
	return status;
}

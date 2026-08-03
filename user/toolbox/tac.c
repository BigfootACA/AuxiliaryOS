/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<regex.h>
#include<stdint.h>

static int tac_file(const char*path,const char*separator,bool before,bool regex){
	char*data;
	size_t length,separator_length,boundary_count=0,*boundaries;
	regex_t expression;
	bool compiled=false;
	data=read_all(path,&length);
	if(!data)return -1;
	separator_length=strlen(separator);
	if(!separator_length){
		if(regex){error_msg("separator cannot be empty");free(data);return -3;}
		separator_length=1;
	}
	if(length>(size_t)-1/sizeof(*boundaries)-2){
		free(data);errno=ENOMEM;return -1;
	}
	boundaries=malloc((length+2)*sizeof(*boundaries));
	if(!boundaries){free(data);return -1;}
	if(regex){
		int code=regcomp(&expression,separator,REG_NEWLINE);
		if(code!=0){
			char message[128];
			regerror(code,&expression,message,sizeof(message));
			error_msg("invalid regular expression '%s': %s",separator,message);
			free(boundaries);free(data);return -3;
		}
		compiled=true;
		boundary_count=0;
		for(size_t remaining=length;remaining>0;){
			size_t best_start=(size_t)-1,best_end=0;
			char saved=data[remaining];
			data[remaining]=0;
			for(size_t at=0;at<remaining;at++){
				regmatch_t match;
				int flags=at&&data[at-1]!='\n'?REG_NOTBOL:0;
				if(regexec(&expression,data+at,1,&match,flags)==0&&match.rm_so==0){
					best_start=at;best_end=at+(size_t)match.rm_eo;
				}
			}
			data[remaining]=saved;
			if(best_start==(size_t)-1)break;
			boundaries[boundary_count++]=before?best_start:best_end;
			remaining=best_start;
		}
		for(size_t left=0,right=boundary_count?boundary_count-1:0;left<right;left++,right--){
			size_t value=boundaries[left];boundaries[left]=boundaries[right];boundaries[right]=value;
		}
	}else{
		boundaries[boundary_count++]=0;
		for(size_t at=0;at+separator_length<=length;){
		char*match=memmem(data+at,length-at,separator,separator_length);
		if(!match)break;
		at=(size_t)(match-data)+separator_length;
		boundaries[boundary_count++]=before?at-separator_length:at;
		}
	}
	if(!boundary_count||boundaries[0]!=0){
		memmove(boundaries+1,boundaries,boundary_count*sizeof(*boundaries));
		boundaries[0]=0;boundary_count++;
	}
	if(boundaries[boundary_count-1]!=length)
		boundaries[boundary_count++]=length;
	for(size_t at=boundary_count-1;at>0;at--)
		if(full_write(
			1,data+boundaries[at-1],boundaries[at]-boundaries[at-1]
		)<0){if(compiled)regfree(&expression);free(boundaries);free(data);return -2;}
	if(compiled)regfree(&expression);
	free(boundaries);
	free(data);
	return 0;
}

int tac_main(int argc,char**argv){
	static const struct option long_options[]={
		{"before",no_argument,NULL,'b'},{"regex",no_argument,NULL,'r'},
		{"separator",required_argument,NULL,'s'},{NULL,0,NULL,0},
	};
	const char*separator="\n";
	bool before=false,regex=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"brs:",long_options,NULL))!=-1)switch(option){
		case 'b':before=true;break;
		case 'r':regex=true;break;
		case 's':separator=optarg;break;
		default:return 1;
	}
	if(optind==argc){
		int result=tac_file(NULL,separator,before,regex);
		if(result<0&&result!=-3)perror_msg(result==-2?"standard output":NULL);
		return result<0?1:0;
	}
	for(;optind<argc;optind++){
		int result=tac_file(argv[optind],separator,before,regex);
		if(result<0){
			if(result!=-3)
				perror_msg(result==-2?"standard output":argv[optind]);
			status=1;
		}
		if(result==-2)break;
	}
	return status;
}

/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

static bool env_named(const char*entry,const char*name){
	size_t n=strlen(name);
	return !strncmp(entry,name,n)&&entry[n]=='=';
}

static void env_remove(char**env,size_t*count,const char*name){
	size_t i=0;
	while(i<*count){
		if(env_named(env[i],name)){
			memmove(env+i,env+i+1,(*count-i)*sizeof(*env));
			(*count)--;
		}else i++;
	}
}

static int env_assign(char**env,size_t*count,const char*entry){
	const char*equal=strchr(entry,'=');
	char name[256];
	size_t len,i;
	if(!equal)return -1;
	len=(size_t)(equal-entry);
	if(!len||len>=sizeof(name))return -1;
	memcpy(name,entry,len);
	name[len]=0;
	for(i=0;i<*count;i++)if(env_named(env[i],name)){
		env[i]=(char*)entry;
		return 0;
	}
	env[(*count)++]=(char*)entry;
	env[*count]=NULL;
	return 0;
}

int env_main(int argc,char**argv){
	bool null_output=false;
	const char*argv0=NULL;
	const char*directory=NULL;
	char**env;
	size_t base=0,count=0,capacity;
	int i=1;
	while(environ&&environ[base])base++;
	capacity=base+(size_t)argc+1;
	if(!(env=calloc(capacity,sizeof(*env)))){perror_msg(NULL);return 125;}
	memcpy(env,environ,base*sizeof(*env));
	count=base;
	while(i<argc){
		const char*arg=argv[i];
		if(!strcmp(arg,"-")){count=0;i++;continue;}
		if(option_end(arg)){i++;break;}
		if(arg[0]!='-'||!arg[1]){
			if(!strchr(arg,'='))break;
			if(env_assign(env,&count,arg)<0){
				error_msg("invalid assignment '%s'",arg);
				free(env);
				return 125;
			}
			i++;
			continue;
		}
		for(int at=1;arg[at];at++){
			const char*value;
			char option=arg[at];
			if(option=='i'){count=0;continue;}
			if(option=='0'){null_output=true;continue;}
			if(option!='u'&&option!='a'&&option!='C'){
				error_msg("invalid option -- '%c'",option);
				free(env);
				return 125;
			}
			value=arg[at+1]?arg+at+1:(i+1<argc?argv[++i]:NULL);
			if(!value){
				error_msg("option requires an argument -- '%c'",option);
				free(env);
				return 125;
			}
			if(option=='u')env_remove(env,&count,value);
			else if(option=='a')argv0=value;
			else directory=value;
			break;
		}
		i++;
	}
	if(i==argc){
		if(argv0||directory){
			error_msg("must specify a command with -%c",argv0?'a':'C');
			free(env);
			return 125;
		}
		for(size_t n=0;n<count;n++){
			size_t length=strlen(env[n]);
			if(full_write(1,env[n],length)<0||
			   full_write(1,null_output?"\0":"\n",1)<0){
				perror_msg("standard output");
				free(env);
				return 125;
			}
		}
		free(env);
		return 0;
	}
	if(null_output){
		error_msg("cannot combine --null with a command");
		free(env);
		return 125;
	}
	if(directory&&chdir(directory)<0){
		perror_msg(directory);
		free(env);
		return 125;
	}
	{
		const char*command=argv[i];
		if(argv0)argv[i]=(char*)argv0;
		execvpe_env(command,argv+i,env);
		int ret=errno==ENOENT?127:126;
		perror_msg(command);
		free(env);
		return ret;
	}
}

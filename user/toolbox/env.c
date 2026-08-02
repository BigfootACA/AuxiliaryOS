/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

static bool env_named(const char*entry,const char*name,size_t length){
	const char*equal=strchr(entry,'=');
	return equal&&(size_t)(equal-entry)==length&&!memcmp(entry,name,length);
}

static void env_remove(char**env,size_t*count,const char*name){
	size_t length=strlen(name);
	size_t i=0;
	while(i<*count){
		if(env_named(env[i],name,length)){
			memmove(env+i,env+i+1,(*count-i)*sizeof(*env));
			(*count)--;
		}else i++;
	}
}

static void env_clear(char**env,size_t*count){
	*count=0;
	env[0]=NULL;
}

static int env_assign(char**env,size_t*count,const char*entry){
	const char*equal=strchr(entry,'=');
	size_t len,i;
	if(!equal)return -1;
	len=(size_t)(equal-entry);
	for(i=0;i<*count;i++)if(env_named(env[i],entry,len)){
		env[i]=(char*)entry;
		return 0;
	}
	env[(*count)++]=(char*)entry;
	env[*count]=NULL;
	return 0;
}

int env_main(int argc,char**argv){
	static const struct option long_options[]={
		{"argv0",required_argument,NULL,'a'},
		{"chdir",required_argument,NULL,'C'},
		{"help",no_argument,NULL,1},
		{"ignore-environment",no_argument,NULL,'i'},
		{"null",no_argument,NULL,'0'},
		{"unset",required_argument,NULL,'u'},
		{NULL,0,NULL,0},
	};
	bool null_output=false;
	const char*argv0=NULL;
	const char*directory=NULL;
	char**env;
	size_t base=0,count=0,capacity;
	int i,option;
	while(environ&&environ[base])base++;
	capacity=base+(size_t)argc+1;
	if(!(env=calloc(capacity,sizeof(*env)))){perror_msg(NULL);return 125;}
	memcpy(env,environ,base*sizeof(*env));
	count=base;
	optind=0;
	while((option=getopt_long(argc,argv,"+0a:C:iu:",long_options,NULL))!=-1)
		switch(option){
			case '0':null_output=true;break;
			case 'a':argv0=optarg;break;
			case 'C':directory=optarg;break;
			case 'i':env_clear(env,&count);break;
			case 'u':
				if(!*optarg||strchr(optarg,'=')){
					error_msg("invalid variable name '%s'",optarg);
					free(env);return 125;
				}
				env_remove(env,&count,optarg);break;
			case 1:
				free(env);
				return toolbox_print_help("env")<0?125:0;
			default:free(env);return 125;
		}
	i=optind;
	if(i<argc&&!strcmp(argv[i],"-")){env_clear(env,&count);i++;}
	while(i<argc&&strchr(argv[i],'=')){
		if(env_assign(env,&count,argv[i])<0){
			error_msg("invalid assignment '%s'",argv[i]);
			free(env);return 125;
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

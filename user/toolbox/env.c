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
	bool empty=false;
	char**env;
	size_t base=0,count=0,capacity;
	int i=1;
	while(environ&&environ[base])base++;
	capacity=base+(size_t)argc+1;
	if(!(env=calloc(capacity,sizeof(*env)))){perror_msg(NULL);return 125;}
	while(i<argc){
		const char*name=NULL;
		if(!strcmp(argv[i],"-")||!strcmp(argv[i],"-i")||
		   !strcmp(argv[i],"--ignore-environment")){
			empty=true;count=0;i++;continue;
		}
		if(!strcmp(argv[i],"-u")||!strcmp(argv[i],"--unset")){
			if(i+1>=argc){error_msg("option requires an argument -- 'u'");free(env);return 125;}
			name=argv[i+1];i+=2;
		}else if(!strncmp(argv[i],"--unset=",8)){name=argv[i]+8;i++;}
		else if(option_end(argv[i])){i++;break;}
		else break;
		if(!empty&&count==0){
			memcpy(env,environ,base*sizeof(*env));
			count=base;
		}
		env_remove(env,&count,name);
	}
	if(!empty&&count==0){
		memcpy(env,environ,base*sizeof(*env));
		count=base;
	}
	while(i<argc&&strchr(argv[i],'=')){
		if(env_assign(env,&count,argv[i])<0){
			error_msg("invalid assignment '%s'",argv[i]);
			free(env);
			return 125;
		}
		i++;
	}
	if(i==argc){
		size_t n;
		for(n=0;n<count;n++)puts(env[n]);
		free(env);
		return 0;
	}
	execvpe_env(argv[i],argv+i,env);
	{
		int ret=errno==ENOENT?127:126;
		perror_msg(argv[i]);
		free(env);
		return ret;
	}
}

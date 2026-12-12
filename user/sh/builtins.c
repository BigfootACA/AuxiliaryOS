/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Builtins which must run in the shell process. */
#include"sh.h"
#include<limits.h>

extern int sh_builtin_test(int argc,char**argv);

static int builtin_cd(int argc,char**argv){
	const char*path=argc>1?argv[1]:sh_get_var("HOME");
	char cwd[2048];
	if(!getcwd(cwd,sizeof(cwd)))cwd[0]=0;
	if(!strcmp(path,"-"))path=sh_get_var("OLDPWD");
	if(chdir(path)<0){
		sh_fdprintf(2,"sh: cd: %s: %s\n",path,strerror(errno));
		return 1;
	}
	sh_set_var("OLDPWD",cwd,true);
	if(getcwd(cwd,sizeof(cwd))){
		sh_set_var("PWD",cwd,true);
		if(argc>1&&!strcmp(argv[1],"-"))puts(cwd);
	}
	return 0;
}

// umask [MODE]: say the mask, or set it from octal
static int builtin_umask(int argc,char**argv){
	mode_t mask;
	char*end;
	long value;
	if(argc<2){
		mask=umask(0);
		umask(mask);
		printf("%04o\n",(unsigned)mask);
		return 0;
	}
	value=strtol(argv[1],&end,8);
	if(!argv[1][0]||*end||value<0||value>0777){
		sh_fdprintf(2,"sh: umask: %s: invalid mode\n",argv[1]);
		return 1;
	}
	umask((mode_t)value);
	return 0;
}

static int builtin_pwd(void){
	char path[2048];
	if(!getcwd(path,sizeof(path))){
		sh_fdprintf(2,"sh: pwd: %s\n",strerror(errno));
		return 1;
	}
	puts(path);
	return 0;
}

static int builtin_echo(int argc,char**argv){
	bool newline=true;
	bool first=true;
	int i=1;
	if(i<argc&&!strcmp(argv[i],"-n")){
		newline=false;
		i++;
	}
	for(;i<argc;i++){
		if(!first)putchar(' ');
		put(argv[i]);
		first=false;
	}
	if(newline)putchar('\n');
	return 0;
}

static int builtin_export(int argc,char**argv){
	int i;
	for(i=1;i<argc;i++){
		char*equals=strchr(argv[i],'=');
		variable*entry;
		if(equals){
			*equals=0;
			sh_set_var(argv[i],equals+1,true);
			*equals='=';
			continue;
		}
		entry=sh_find_var(argv[i]);
		if(entry)entry->exported=true;
		else sh_set_var(argv[i],"",true);
	}
	return 0;
}

static int builtin_set(int argc,char**argv){
	size_t i;
	if(argc>=2&&!strcmp(argv[1],"--"))
		return sh_set_positional(argc-2,argv+2)<0?1:0;
	if(argc>1){
		/* only the noglob option is supported besides -- */
		if(argc==2&&(!strcmp(argv[1],"-f")||!strcmp(argv[1],"+f"))){
			sh_noglob=argv[1][0]=='-';
			return 0;
		}
		if(argc==3&&!strcmp(argv[2],"noglob")&&
		   (!strcmp(argv[1],"-o")||!strcmp(argv[1],"+o"))){
			sh_noglob=argv[1][0]=='-';
			return 0;
		}
		sh_fdprintf(2,"sh: set: only set -- is supported\n");
		return 2;
	}
	for(i=0;i<sh_var_count;i++)
		printf("%s=%s\n",sh_vars[i].name,sh_vars[i].value);
	return 0;
}

static int builtin_read(int argc,char**argv){
	char buffer[2048];
	if(sh_read_line_fd(0,buffer,sizeof(buffer))<0)return 1;
	return sh_set_var(argc>1?argv[1]:"REPLY",buffer,false)<0?1:0;
}

static int builtin_exec(int argc,char**argv){
	char**env;
	int error;
	if(argc<2)return 0;
	env=sh_build_env();
	sh_exec_external(argv[1],argv+1,env);
	error=errno;
	sh_fdprintf(2,"sh: %s: %s\n",argv[1],strerror(error));
	sh_free_env(env);
	return error==ENOENT?127:126;
}

static int builtin_source(int argc,char**argv){
	char*text;
	int status;
	if(argc<2)return 2;
	if(!(text=sh_read_file(argv[1]))){
		sh_fdprintf(2,"sh: %s: %s\n",argv[1],strerror(errno));
		return 1;
	}
	status=sh_eval(text);
	free(text);
	return status;
}

static int loop_level_error(const char*name,const char*value){
	sh_fdprintf(2,"sh: %s: %s: invalid loop level\n",name,value);
	if(!sh_interactive){
		sh_should_exit=true;
		sh_exit_status=2;
	}
	return 2;
}

static int builtin_loop_control(
	int argc,char**argv,sh_flow_kind flow
){
	const char*value=argc>1?argv[1]:NULL;
	unsigned long level=1;
	char*end;
	if(value&&*value){
		while(*value==' '||*value=='\t'||*value=='\n')value++;
		if(*value){
			if(*value<'0'||*value>'9')
				return loop_level_error(argv[0],value);
			errno=0;
			level=strtoul(value,&end,10);
			if(*end||errno==ERANGE||!level||level>UINT_MAX)
				return loop_level_error(argv[0],value);
		}
	}
	if(!sh_loop_depth){
		sh_fdprintf(
			2,"sh: %s: only meaningful in a loop\n",argv[0]
		);
		return 1;
	}
	sh_flow=flow;
	sh_flow_level=(unsigned int)level;
	return 0;
}

bool sh_builtin_name(const char*name){
	static const char*names[]={
		":","true","false","cd","pwd","echo","export","unset",
		"set","shift","read","test","[","exit","exec",".","source","umask",
		"break","continue"
	};
	size_t i;
	if(sh_job_builtin_name(name))return true;
	for(i=0;i<SH_ARRAY_SIZE(names);i++)
		if(!strcmp(name,names[i]))return true;
	return false;
}

int sh_builtin(int argc,char**argv,bool child,bool*found){
	int i,status;
	*found=true;
	if(argc==0)return 0;
	if(sh_job_builtin_name(argv[0]))return sh_job_builtin(argc,argv);
	if(!strcmp(argv[0],":")||!strcmp(argv[0],"true"))return 0;
	if(!strcmp(argv[0],"false"))return 1;
	if(!strcmp(argv[0],"cd"))return builtin_cd(argc,argv);
	if(!strcmp(argv[0],"pwd"))return builtin_pwd();
	if(!strcmp(argv[0],"umask"))return builtin_umask(argc,argv);
	if(!strcmp(argv[0],"echo"))return builtin_echo(argc,argv);
	if(!strcmp(argv[0],"export"))return builtin_export(argc,argv);
	if(!strcmp(argv[0],"unset")){
		for(i=1;i<argc;i++)sh_unset_var(argv[i]);
		return 0;
	}
	if(!strcmp(argv[0],"set"))return builtin_set(argc,argv);
	if(!strcmp(argv[0],"shift")){
		i=argc>1?atoi(argv[1]):1;
		return sh_shift_positional(i)<0?1:0;
	}
	if(!strcmp(argv[0],"read"))return builtin_read(argc,argv);
	if(!strcmp(argv[0],"test")||!strcmp(argv[0],"["))
		return sh_builtin_test(argc,argv);
	if(!strcmp(argv[0],"exit")){
		status=argc>1?atoi(argv[1]):sh_last_status;
		if(child)exit(status);
		sh_should_exit=true;
		sh_exit_status=status;
		return status;
	}
	if(!strcmp(argv[0],"exec"))return builtin_exec(argc,argv);
	if(!strcmp(argv[0],".")||!strcmp(argv[0],"source"))
		return builtin_source(argc,argv);
	if(!strcmp(argv[0],"break"))
		return builtin_loop_control(argc,argv,SH_FLOW_BREAK);
	if(!strcmp(argv[0],"continue"))
		return builtin_loop_control(argc,argv,SH_FLOW_CONTINUE);
	*found=false;
	return 0;
}

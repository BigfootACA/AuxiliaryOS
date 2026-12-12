/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Shell process state, variables and environment. */
#include"sh.h"

variable sh_vars[SH_MAX_VARS];
size_t sh_var_count;
int sh_last_status;
pid_t sh_pid;
pid_t sh_last_background_pid;
pid_t sh_pgid;
bool sh_interactive;
struct termios sh_termios;
char**sh_argv;
int sh_argc;
bool sh_in_subshell;
bool sh_should_exit;
int sh_exit_status;
bool sh_noglob;
bool sh_subst_ran;
int sh_subst_status;
sh_flow_kind sh_flow;
unsigned int sh_flow_level;
unsigned int sh_loop_depth;
static shell_function sh_functions[SH_MAX_FUNCTIONS];
static size_t sh_function_count;

int sh_fdprintf(int fd,const char*fmt,...){
	va_list args;
	char*text=NULL;
	int length;
	va_start(args,fmt);
	length=(int)vasprintf(&text,fmt,args);
	va_end(args);
	if(text){
		write(fd,text,(size_t)length);
		free(text);
	}
	return length;
}

void*sh_grow_array(void*ptr,size_t*capacity,size_t need,size_t size){
	void*next;
	size_t use=*capacity?*capacity:8;
	while(use<need)use*=2;
	if(use==*capacity)return ptr;
	if(!(next=realloc(ptr,use*size)))return NULL;
	*capacity=use;
	return next;
}

bool sh_name_ok(const char*name,size_t length){
	size_t i;
	if(!length)return false;
	if(!((name[0]>='a'&&name[0]<='z')||
	     (name[0]>='A'&&name[0]<='Z')||name[0]=='_'))return false;
	for(i=1;i<length;i++)if(!(
		(name[i]>='a'&&name[i]<='z')||
		(name[i]>='A'&&name[i]<='Z')||
		(name[i]>='0'&&name[i]<='9')||name[i]=='_'
	))return false;
	return true;
}

variable*sh_find_var(const char*name){
	size_t i;
	for(i=0;i<sh_var_count;i++)
		if(!strcmp(sh_vars[i].name,name))return &sh_vars[i];
	return NULL;
}

const char*sh_get_var(const char*name){
	variable*entry=sh_find_var(name);
	return entry?entry->value:"";
}

int sh_set_var(const char*name,const char*value,bool exported){
	char*copy;
	variable*entry=sh_find_var(name);
	if(!entry){
		if(sh_var_count>=SH_ARRAY_SIZE(sh_vars))return -1;
		entry=&sh_vars[sh_var_count++];
		entry->name=strdup(name);
		entry->value=NULL;
		entry->exported=false;
		if(!entry->name)return -1;
	}
	if(!(copy=strdup(value?:"")))return -1;
	free(entry->value);
	entry->value=copy;
	if(exported)entry->exported=true;
	return 0;
}

void sh_unset_var(const char*name){
	size_t i;
	for(i=0;i<sh_var_count;i++)if(!strcmp(sh_vars[i].name,name)){
		free(sh_vars[i].name);
		free(sh_vars[i].value);
		sh_vars[i]=sh_vars[--sh_var_count];
		return;
	}
}

shell_function*sh_find_function(const char*name){
	size_t i;
	for(i=0;i<sh_function_count;i++)
		if(!strcmp(sh_functions[i].name,name))return &sh_functions[i];
	return NULL;
}

int sh_set_function(const char*name,const node*body){
	shell_function*entry=sh_find_function(name);
	node*copy;
	char*copy_name=NULL;
	if(!name||!body||!(copy=sh_clone_node(body)))return -1;
	if(!entry){
		if(sh_function_count>=SH_ARRAY_SIZE(sh_functions)){
			sh_free_node(copy);
			return -1;
		}
		if(!(copy_name=strdup(name))){
			sh_free_node(copy);
			return -1;
		}
		entry=&sh_functions[sh_function_count++];
		entry->name=copy_name;
	}else sh_free_node(entry->body);
	entry->body=copy;
	return 0;
}

void sh_free_argv(char**argv){
	size_t i;
	if(!argv)return;
	for(i=0;argv[i];i++)free(argv[i]);
	free(argv);
}

int sh_set_positional(int argc,char*const argv[]){
	char**copy;
	int i;
	if(argc<0)return -1;
	if(!(copy=zalloc(((size_t)argc+1)*sizeof(*copy))))return -1;
	for(i=0;i<argc;i++)if(!(copy[i]=strdup(argv[i]))){
		sh_free_argv(copy);
		return -1;
	}
	sh_free_argv(sh_argv);
	sh_argv=copy;
	sh_argc=argc;
	return 0;
}

int sh_shift_positional(int count){
	int i;
	if(count<0||count>sh_argc)return -1;
	for(i=0;i<count;i++)free(sh_argv[i]);
	memmove(
		sh_argv,sh_argv+count,
		(size_t)(sh_argc-count+1)*sizeof(*sh_argv)
	);
	sh_argc-=count;
	return 0;
}

char**sh_build_env(void){
	char**env=zalloc((sh_var_count+1)*sizeof(*env));
	size_t i,count=0;
	if(!env)return NULL;
	for(i=0;i<sh_var_count;i++)if(sh_vars[i].exported){
		size_t length=strlen(sh_vars[i].name)+strlen(sh_vars[i].value)+2;
		env[count]=malloc(length);
		if(env[count])snprintf(
			env[count++],length,"%s=%s",sh_vars[i].name,sh_vars[i].value
		);
	}
	return env;
}

void sh_free_env(char**env){
	sh_free_argv(env);
}

void sh_init_vars(char*argv0){
	size_t i;
	char cwd[2048];
	sh_set_var("0",argv0,true);
	sh_set_var("PATH","/bin:/sbin",true);
	sh_set_var("HOME","/",true);
	sh_set_var("TERM","linux",true);
	// host: working directory #, which interactive.c expands
	sh_set_var("PS1","\\h: \\w \\$ ",false);
	if(getcwd(cwd,sizeof(cwd)))sh_set_var("PWD",cwd,true);
	if(!environ)return;
	for(i=0;environ[i];i++){
		char*copy=strdup(environ[i]);
		char*equals=copy?strchr(copy,'='):NULL;
		if(equals){
			*equals=0;
			sh_set_var(copy,equals+1,true);
		}
		free(copy);
	}
}

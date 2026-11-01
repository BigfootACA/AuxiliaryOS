/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A compact POSIX-style command interpreter with interactive job control.
 */

#include"sh.h"

static int run_command(int argc,char**argv,int index){
	if(index+1>=argc)return 2;
	if(index+2<argc){
		sh_set_var("0",argv[index+2],true);
		if(sh_set_positional(argc-index-3,argv+index+3)<0)return 1;
	}else if(sh_set_positional(0,NULL)<0)return 1;
	sh_last_status=sh_eval(argv[index+1]);
	return sh_should_exit?sh_exit_status:sh_last_status;
}

static int run_script(int argc,char**argv,int index){
	char*text;
	sh_set_var("0",argv[index],true);
	if(sh_set_positional(argc-index-1,argv+index+1)<0)return 1;
	if(!(text=sh_read_file(argv[index]))){
		sh_fdprintf(2,"sh: %s: %s\n",argv[index],strerror(errno));
		return 127;
	}
	sh_last_status=sh_eval(text);
	free(text);
	return sh_should_exit?sh_exit_status:sh_last_status;
}

static int run_stdin(void){
	char*text;
	if(sh_set_positional(0,NULL)<0)return 1;
	if(!(text=sh_read_all(0)))return 1;
	sh_last_status=sh_eval(text);
	free(text);
	return sh_should_exit?sh_exit_status:sh_last_status;
}

static int run_interactive(void){
	char*line;
	if(sh_set_positional(0,NULL)<0)return 1;
	while(!sh_should_exit){
		sh_reap_jobs();
		line=sh_interactive_line();
		if(!line)break;
		if(*line)sh_last_status=sh_eval(line);
		free(line);
	}
	putchar('\n');
	return sh_should_exit?sh_exit_status:sh_last_status;
}

static void run_login_profile(const char*argv0){
	char*profile;
	if(!argv0||argv0[0]!='-')return;
	profile=sh_read_file("/etc/profile");
	if(!profile)return;
	sh_last_status=sh_eval(profile);
	free(profile);
}

int sh_main(int argc,char**argv){
	int index=1;
	sh_init_vars(argv[0]);
	sh_pid=getpid();
	sh_interactive=argc==1&&isatty(0);
	sh_init_job_control();
	run_login_profile(argv[0]);
	if(index<argc&&!strcmp(argv[index],"-c"))
		return run_command(argc,argv,index);
	if(index<argc)return run_script(argc,argv,index);
	if(!sh_interactive)return run_stdin();
	return run_interactive();
}

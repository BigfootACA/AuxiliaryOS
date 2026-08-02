/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

static int exec_status(const char*command){
	int status=errno==ENOENT?127:126;
	perror_msg(command);
	return status;
}

int setsid_main(int argc,char**argv){
	static const struct option long_options[]={
		{"ctty",no_argument,NULL,'c'},
		{"fork",no_argument,NULL,'f'},
		{"help",no_argument,NULL,'h'},
		{"wait",no_argument,NULL,'w'},
		{NULL,0,NULL,0},
	};
	bool controlling=false,always_fork=false,wait_child=false;
	pid_t pid;
	int option,status;
	optind=0;
	while((option=getopt_long(argc,argv,"+cfhw",long_options,NULL))!=-1)
		switch(option){
			case 'c':controlling=true;break;
			case 'f':always_fork=true;break;
			case 'w':wait_child=true;break;
			case 'h':return toolbox_print_help("setsid")<0?1:0;
			default:return 1;
		}
	if(optind==argc){error_msg("missing operand");return 1;}
	if(always_fork||wait_child||getpgrp()==getpid()){
		pid=fork();
		if(pid<0){perror_msg(NULL);return 1;}
		if(pid>0){
			if(!wait_child)return 0;
			do pid=waitpid(pid,&status,0);while(pid<0&&errno==EINTR);
			if(pid<0){perror_msg(NULL);return 1;}
			if(WIFEXITED(status))return WEXITSTATUS(status);
			if(WIFSIGNALED(status))return 128+WTERMSIG(status);
			return 1;
		}
	}
	if(setsid()<0){perror_msg(NULL);return 1;}
	if(controlling&&ioctl(0,TIOCSCTTY,(uintn_t)1)<0){perror_msg(NULL);return 1;}
	execvp(argv[optind],argv+optind);
	return exec_status(argv[optind]);
}

static int redirect_stdin(void){
	int fd=open("/dev/null",O_RDONLY);
	if(fd<0){perror_msg("/dev/null");return -1;}
	if(dup2(fd,0)<0){perror_msg(NULL);if(fd>2)close(fd);return -1;}
	if(fd>2)close(fd);
	return 0;
}

static int open_nohup_output(char*path,size_t size){
	const char*home;
	int fd;
	strlcpy(path,"nohup.out",size);
	fd=open(path,O_WRONLY|O_CREAT|O_APPEND,0600);
	if(fd>=0)return fd;
	home=env_get(environ,"HOME");
	if(!home||join_path(path,size,home,"nohup.out")<0)return -1;
	return open(path,O_WRONLY|O_CREAT|O_APPEND,0600);
}

static int redirect_stdout(void){
	char path[2048];
	int fd=open_nohup_output(path,sizeof(path));
	if(fd<0){perror_msg("nohup.out");return -1;}
	if(dup2(fd,1)<0){perror_msg(NULL);if(fd>2)close(fd);return -1;}
	if(fd>2)close(fd);
	error_msg("appending output to %s",path);
	return 0;
}

int nohup_main(int argc,char**argv){
	bool stderr_tty;
	int command=1;
	if(argc>1&&!strcmp(argv[1],"--help"))
		return toolbox_print_help("nohup")<0?125:0;
	if(command<argc&&option_end(argv[command]))command++;
	if(command==argc){error_msg("missing operand");return 125;}
	if(command==1&&argv[command][0]=='-'&&argv[command][1]){
		error_msg("invalid option -- '%s'",argv[command]);return 125;
	}
	stderr_tty=isatty(2);
	if(signal(SIGHUP,SIG_IGN)==SIG_ERR){perror_msg(NULL);return 125;}
	if(isatty(0)&&redirect_stdin()<0)return 125;
	if(isatty(1)&&redirect_stdout()<0)return 125;
	if(stderr_tty&&dup2(1,2)<0){perror_msg(NULL);return 125;}
	execvp(argv[command],argv+command);
	return exec_status(argv[command]);
}

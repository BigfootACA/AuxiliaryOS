/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"logd.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static logd daemon;
static volatile sig_atomic_t stopping;

static void stop(int sig){
	(void)sig;
	stopping=1;
}

int logd_applet_main(int argc,char**argv){
	int result;
	logd_init(&daemon);
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--file")&&i+1<argc&&argv[i+1][0]=='/'&&strlen(argv[i+1])<1000)
			daemon.file_path=argv[++i];
		else if((!strcmp(argv[i],"--max-size")||!strcmp(argv[i],"--max-age"))&&i+1<argc){
			bool age=!strcmp(argv[i],"--max-age");
			char*end;
			unsigned long long value=strtoull(argv[++i],&end,10);
			if(!argv[i][0]||*end||value>(age?31536000:1073741824)||(!age&&value<8192))return 2;
			if(age)daemon.max_age=value*1000000;else daemon.max_size=value;
		}
		else if(!strcmp(argv[i],"--console-level")&&i+1<argc){
			char*end;
			long level=strtol(argv[++i],&end,10);
			if(!argv[i][0]||*end||level< -1||level>AUX_LOG_WARN)return 2;
			daemon.console_level=level;
		}else{
			puts("Usage: logd [--file /persistent/path/log] [--max-size BYTES] [--max-age SECONDS] [--console-level -1..4]");
			return !strcmp(argv[i],"--help")?0:2;
		}
	}
	if(signal(SIGTERM,stop)==SIG_ERR||signal(SIGINT,stop)==SIG_ERR||signal(SIGPIPE,SIG_IGN)==SIG_ERR)return 1;
	if(logd_open(&daemon)<0){logd_close(&daemon);return 1;}
	const char*ready=getenv("ESYSMGR_STARTUP_FD");
	if(ready){
		int fd=atoi(ready);
		if(fd>=3){(void)write(fd,"OK\n",3);close(fd);}
	}
	result=logd_run(&daemon,&stopping);
	logd_close(&daemon);
	return result<0?1:0;
}

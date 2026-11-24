/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wallpaperd.h"
#include<aux-log.h>
#include<errno.h>
#include<limits.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static volatile sig_atomic_t wallpaperd_stopping;

static void wallpaperd_signal(int signal_number){
	(void)signal_number;wallpaperd_stopping=1;
}

static int wallpaperd_env_fd(void){
	const char*text=getenv("ESYSMGR_BUS_FD");
	char*end;
	long value;
	if(!text||!text[0]){errno=ENOTCONN;return -1;}
	errno=0;value=strtol(text,&end,10);
	if(errno||*end||value<0||value>INT_MAX){errno=EINVAL;return -1;}
	return (int)value;
}

int wallpaperd_main(int argc,char**argv){
	wallpaperd state;
	int source,bus,result,saved;
	if(argc!=1){fprintf(stderr,"Usage: %s\n",argv[0]);return 2;}
	if(signal(SIGINT,wallpaperd_signal)==SIG_ERR||signal(SIGTERM,wallpaperd_signal)==SIG_ERR||
		signal(SIGPIPE,SIG_IGN)==SIG_ERR)return 1;
	if((source=wallpaperd_env_fd())<0){aux_log(AUX_LOG_ERR,"wallpaperd","bus: %s",strerror(errno));return 1;}
	if((bus=ipcbus_import(source))<0){saved=errno;close(source);errno=saved;return 1;}
	close(source);
	if(wallpaperd_open(&state,bus,WALLPAPER_STATE_DIR,true)<0){saved=errno;aux_log(AUX_LOG_ERR,"wallpaperd","open: %s",strerror(saved));return 1;}
	{
		const char*fd_text=getenv("ESYSMGR_STARTUP_FD");
		if(fd_text&&fd_text[0]){char*end;long fd=strtol(fd_text,&end,10);if(!*end&&fd>=0&&fd<=INT_MAX){if(write((int)fd,"OK\n",3)!=3)aux_log(AUX_LOG_WARN,"wallpaperd","ready: %s",strerror(errno));close((int)fd);}}
	}
	result=wallpaperd_run(&state,&wallpaperd_stopping);
	if(result<0)aux_log(AUX_LOG_ERR,"wallpaperd","run: %s",strerror(errno));
	wallpaperd_close(&state);
	return result<0?1:0;
}

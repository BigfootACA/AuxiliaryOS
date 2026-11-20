/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"thermal.h"
#include<errno.h>
#include<limits.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static volatile sig_atomic_t stopping;

static void stop_service(int signal_number){
	(void)signal_number;
	stopping=1;
}

static int ready(void){
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char*end;
	long fd;
	if(!text||!text[0])return 0;
	errno=0;
	fd=strtol(text,&end,10);
	if(errno||*end||fd<0||fd>INT32_MAX)return -1;
	if(write((int)fd,"OK\n",3)!=3)return -1;
	close((int)fd);
	return 0;
}

int main(int argc,char**argv){
	thermal_service service;
	const char*path=THERMAL_BUS_PATH;
	int result;
	setvbuf(stdout,NULL,_IONBF,0);
	setvbuf(stderr,NULL,_IONBF,0);
	if(argc>1&&!strcmp(argv[1],"--help")){
		printf("Usage: thermal-status [--path PATH]\n");
		return 0;
	}
	if(argc==3&&!strcmp(argv[1],"--path")&&argv[2][0]=='/')path=argv[2];
	else if(argc!=1)return 2;
	if(signal(SIGINT,stop_service)==SIG_ERR||
	   signal(SIGTERM,stop_service)==SIG_ERR||
	   signal(SIGPIPE,SIG_IGN)==SIG_ERR)return 1;
	if(thermal_service_open(&service,path)<0){
		int error=errno?errno:EIO;
		fprintf(stderr,"thermal-status: open: %s\n",strerror(error));
		return 1;
	}
	if(ready()<0){
		perror("thermal-status: ready");
		(void)thermal_service_close(&service);
		return 1;
	}
	while(!stopping){
		result=thermal_service_poll(&service,1000);
		if(result<0&&errno!=EINTR){
			perror("thermal-status: poll");
			break;
		}
		if(!result&&!service.poll_refreshed&&
		   thermal_service_refresh(&service)<0&&errno!=EINTR)
			fprintf(stderr,"thermal-status: refresh: %s\n",strerror(errno));
	}
	result=thermal_service_close(&service);
	return result<0?1:0;
}

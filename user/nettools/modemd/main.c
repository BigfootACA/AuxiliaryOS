/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Modem service skeleton. The WWAN/QMI/rmnet data path and the
 * /system/network/Modem interface are not implemented yet; this unit
 * reserves the service account and lifecycle for that work.
 */
#include<errno.h>
#include<limits.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<unistd.h>
#include"../nettools.h"

static volatile sig_atomic_t stopping;

static void stop(int number){
	(void)number;
	stopping=1;
}

int modemd_main(int argc,char**argv){
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char*end;
	long fd;
	(void)argv;
	if(argc!=1){fprintf(stderr,"usage: modemd\n");return 2;}
	if(text&&*text){
		fd=strtol(text,&end,10);
		if(*end||fd<0||fd>INT_MAX)return EINVAL;
		if(write((int)fd,"OK\n",3)!=3)return errno;
		close((int)fd);
	}
	signal(SIGTERM,stop);
	signal(SIGINT,stop);
	while(!stopping)pause();
	return 0;
}

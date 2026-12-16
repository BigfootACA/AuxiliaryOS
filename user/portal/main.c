/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"portal.h"
#include<portal-permission.h>
#include<errno.h>
#include<gui/i18n.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static portal service;
static volatile sig_atomic_t stopping;
static void stop(int signal){(void)signal;stopping=1;}

int portal_main(int argc,char**argv){
	(void)argc;(void)argv;
	int result=0;
	signal(SIGTERM,stop);signal(SIGINT,stop);signal(SIGPIPE,SIG_IGN);
	gui_i18n_init("portal");
	if(portal_open(&service,NULL)<0){perror("portald");return 1;}
	if(portal_permission_namespace_ensure(service.backend)<0){
		perror("portald: permission store");portal_close(&service);return 1;
	}
	const char*pipe=getenv("ESYSMGR_STARTUP_FD");
	if(pipe){int fd=atoi(pipe);(void)write(fd,"OK\n",3);close(fd);}
	while(!stopping)if(portal_step(&service,-1)<0){
		fprintf(stderr,"portald: %s\n",strerror(errno));result=1;break;
	}
	portal_close(&service);
	return result;
}

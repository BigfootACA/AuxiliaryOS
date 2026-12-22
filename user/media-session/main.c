/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include"media-session-private.h"

static volatile sig_atomic_t stopping;

static void stop_signal(int signal){
	(void)signal;
	stopping=1;
}

int main(void){
	struct sigaction action={.sa_handler=stop_signal};
	sigset_t stops,previous;
	media_session *service;
	if(geteuid()){
		fprintf(stderr,"media-sessiond: root is required\n");
		return 1;
	}
	if(!(service=calloc(1,sizeof(*service)))){
		fprintf(stderr,"media-sessiond: out of memory\n");
		return 1;
	}
	sigemptyset(&action.sa_mask);
	sigaction(SIGTERM,&action,NULL);
	sigaction(SIGINT,&action,NULL);
	if(media_session_init(service)){
		fprintf(stderr,"media-sessiond: cannot publish service: %s\n",
			strerror(errno));
		free(service);
		return 1;
	}
	if(getenv("ESYSMGR_STARTUP_FD")){
		int fd=atoi(getenv("ESYSMGR_STARTUP_FD"));
		(void)write(fd,"OK\n",3);
	}
	// a stop is taken only while waiting, so none falls between the test and the wait
	sigemptyset(&stops);
	sigaddset(&stops,SIGTERM);
	sigaddset(&stops,SIGINT);
	sigprocmask(SIG_BLOCK,&stops,&previous);
	service->wait_mask=&previous;
	while(!stopping){
		if(media_session_poll(service,-1)<0&&errno!=EINTR){
			fprintf(stderr,"media-sessiond: %s\n",strerror(errno));
			break;
		}
	}
	media_session_fini(service);
	free(service);
	return 0;
}

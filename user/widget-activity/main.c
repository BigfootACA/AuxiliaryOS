/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"widget.h"
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<unistd.h>

static volatile sig_atomic_t stopping;
static void stop(int sig){(void)sig;stopping=1;}

static int serve(gui_widget_kind kind){
	widget_service s={0};
	int status=0;
	signal(SIGINT,stop);signal(SIGTERM,stop);signal(SIGPIPE,SIG_IGN);
	if(widget_open(&s,ipcbus_create(),kind,gui_widget_path(kind))<0){perror("widget activity");return 1;}
	const char*pipe=getenv("ESYSMGR_STARTUP_FD");
	if(pipe){int fd=atoi(pipe);(void)write(fd,"OK\n",3);close(fd);}
	while(!stopping)if(widget_step(&s,-1)<0){status=1;break;}
	widget_close(&s);
	return status;
}

int file_activity_main(int argc,char**argv){(void)argv;return argc==1?serve(GUI_WIDGET_FILE):2;}
int input_activity_main(int argc,char**argv){(void)argv;return argc==1?serve(GUI_WIDGET_INPUT):2;}
int message_activity_main(int argc,char**argv){(void)argv;return argc==1?serve(GUI_WIDGET_MESSAGE):2;}

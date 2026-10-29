/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static volatile int stopping;
static void stop(int signal){(void)signal;stopping=1;}

int pkgd_main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"service")){
		signal(SIGTERM,stop);signal(SIGINT,stop);return pkgd_service(&stopping)<0?1:0;
	}
	fprintf(stderr,"Usage: pkgd service\n");return 2;
}

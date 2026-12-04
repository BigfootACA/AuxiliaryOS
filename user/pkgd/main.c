/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>

static volatile int stopping;
static void stop(int signal){(void)signal;stopping=1;}
extern int apphost_main(int argc,char**argv);

int pkgd_main(int argc,char**argv){
	if(argc==10&&!strcmp(argv[1],"apphost"))return apphost_main(argc-1,argv+1);
	if(argc==4&&!strcmp(argv[1],"snapshot")){
		char*end;long input=strtol(argv[2],&end,10);
		if(!argv[2][0]||*end||input<0||input>INT_MAX)return 2;
		long output=strtol(argv[3],&end,10);
		if(!argv[3][0]||*end||output<0||output>INT_MAX)return 2;
		return pkgd_snapshot_child((int)input,(int)output);
	}
	if(argc==2&&!strcmp(argv[1],"service")){
		signal(SIGTERM,stop);signal(SIGINT,stop);return pkgd_service(&stopping)<0?1:0;
	}
	fprintf(stderr,"Usage: pkgd service\n");return 2;
}

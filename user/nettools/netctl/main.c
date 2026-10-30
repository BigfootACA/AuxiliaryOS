/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdio.h>
#include"../nettools.h"
#include"netctl.h"

int netctl_main(int argc,char**argv){
	netctl_options options;
	int command,r;
	if(argc<2){fprintf(stderr,"usage: netctl [OPTION...] COMMAND\n");return 2;}
	if((r=netctl_parse(&options,argc-1,argv+1,&command))){
		fprintf(stderr,"netctl: invalid arguments\n");return 2;
	}
	return netctl_commands(&options,argc-1-command,argv+1+command);
}

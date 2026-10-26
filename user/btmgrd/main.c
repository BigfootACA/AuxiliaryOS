/* SPDX-License-Identifier: GPL-2.0-only */
#include"btmgrd.h"
#include<stdio.h>
#include<unistd.h>

int main(int argc,char**argv){
	(void)argv;
	if(argc!=1){fprintf(stderr,"usage: btmgrd\n");return 2;}
	if(geteuid()){fprintf(stderr,"btmgrd: root is required\n");return 1;}
	return btmgr_run();
}

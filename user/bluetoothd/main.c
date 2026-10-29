/* SPDX-License-Identifier: GPL-2.0-only */
#include"bluetoothd.h"
#include"../nettools/nettools.h"
#include<stdio.h>
#include<unistd.h>

int bluetoothd_main(int argc,char**argv){
	(void)argv;
	if(argc!=1){fprintf(stderr,"usage: bluetoothd\n");return 2;}
	if(geteuid()){fprintf(stderr,"bluetoothd: root is required\n");return 1;}
	return bluetoothd_run();
}

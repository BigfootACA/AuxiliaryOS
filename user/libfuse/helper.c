/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mount.h>

int fusermount3_main(int argc,char**argv){
	const char*options=NULL,*target=NULL;
	int unmount=0,fd=-1;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"-u"))unmount=1;
		else if(!strcmp(argv[i],"-o")&&i+1<argc)options=argv[++i];
		else if(!strcmp(argv[i],"--help")){
			puts("Usage: fusermount3 -u MOUNTPOINT | -o fd=N,rootmode=...,user_id=...,group_id=... MOUNTPOINT");
			return 0;
		}else if(argv[i][0]=='-'||target)return 2;
		else target=argv[i];
	}
	if(!target||(!unmount&&!options))return 2;
	if(!unmount){
		/* The daemon passes its inherited descriptor explicitly. */
		const char*value=strstr(options,"fd=");
		if(!value||(value!=options&&value[-1]!=','))return 2;
		fd=atoi(value+3);
		if(fcntl(fd,F_GETFD)<0){perror("fuse descriptor");return 1;}
	}
	if((unmount?umount(target):mount("fuse",target,"fuse",MS_NOSUID|MS_NODEV,options))<0){
		perror("fusermount3");return 1;
	}
	return 0;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<unistd.h>

static int number(const char*text,unsigned long*value){
	char*end;
	if(!text||!*text){errno=EINVAL;return -1;}
	errno=0;
	*value=strtoul(text,&end,10);
	return errno||*end?-1:0;
}

int main(int argc,char**argv){
	unsigned long uid,gid;
	if(argc<4||number(argv[1],&uid)<0||number(argv[2],&gid)<0){
		fprintf(stderr,"usage: confmgr-drop UID GID COMMAND [ARGUMENT...]\n");
		return 2;
	}
	if(setgroups(0,NULL)<0||setgid((gid_t)gid)<0||setuid((uid_t)uid)<0){
		perror("confmgr-drop");
		return 1;
	}
	execvp(argv[3],argv+3);
	perror(argv[3]);
	return 1;
}

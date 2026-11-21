/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<unistd.h>

int main(void){
	char*const argv[]={(char*)"/bin/sh",
		(char*)"/tests/android-images/guest-fixtures.sh",NULL};
	char*const environment[]={"PATH=/bin:/usr/bin",NULL};
	execve(argv[0],argv,environment);
	perror("exec guest fixtures");
	return errno?errno:1;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"confd.h"
#include<stdio.h>
#include<sys/stat.h>

static volatile sig_atomic_t stopping;

static void confd_signal(int number){
	(void)number;stopping=1;
}

int main(int argc,char**argv){
	confd_store store={0};
	int r;
	(void)argv;
	if(argc!=1){fprintf(stderr,"Usage: confd\n");return 2;}
	umask(0077);
	if(signal(SIGTERM,confd_signal)==SIG_ERR||signal(SIGINT,confd_signal)==SIG_ERR||
		signal(SIGPIPE,SIG_IGN)==SIG_ERR){perror("confd: signal");return 1;}
	r=confd_run(&store,&stopping);
	if(r<0)perror("confd");
	confd_clear(&store);
	return r<0?1:0;
}

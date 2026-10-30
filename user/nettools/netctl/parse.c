/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"../nettools.h"
#include"netctl.h"

int netctl_parse(netctl_options*options,int argc,char *const argv[],
	int*command){
	int i=0;
	memset(options,0,sizeof(*options));
	options->wait=true;options->timeout_ms=60000;
	while(i<argc){
		if(!strcmp(argv[i],"--json"))options->json=true;
		else if(!strcmp(argv[i],"--no-wait"))options->wait=false;
		else if(!strcmp(argv[i],"--timeout")){
			char*end;long value;
			if(++i>=argc)return EINVAL;
			errno=0;value=strtol(argv[i],&end,10);
			if(errno||*end||value<1||value>300000)return EINVAL;
			options->timeout_ms=(int)value;
		}else if(argv[i][0]=='-')return EINVAL;
		else break;
		i++;
	}
	*command=i;
	return i<argc?0:EINVAL;
}

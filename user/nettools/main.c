/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"

typedef int(*net_command)(int,char**);
typedef struct net_applet{const char *name;net_command fn;}net_applet;

static const net_applet applets[]={
	{"arp",arp_main},{"arping",arping_main},{"ifconfig",ifconfig_main},
	{"ip",ip_main},{"ping",ping_main},{"route",route_main},{NULL,NULL},
};

static const net_applet *find(const char *name){
	for(size_t i=0;applets[i].name;i++)if(!strcmp(name,applets[i].name))return &applets[i];
	return NULL;
}

static void help(void){
	puts("Usage: nettools APPLET [ARGUMENT...]\n"
	     "       nettools --help\n\n"
	     "Network utilities: arp arping ifconfig ip ping route");
}

int main(int argc,char **argv){
	const char *name=net_basename(argv[0]);
	const net_applet *applet;
	if(!strcmp(name,"nettools")){
		if(argc<2){help();return 1;}
		if(!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h")){help();return 0;}
		name=argv[1],argv++,argc--;
	}
	applet=find(name);
	if(!applet){net_error("unknown applet '%s'",name);return 127;}
	net_program=applet->name;
	return applet->fn(argc,argv);
}

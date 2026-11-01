/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"multicall.h"
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>

static const char*basename_of(const char*path){
	const char*base;
	if(!path||!*path)return path?:"";
	base=strrchr(path,'/');
	return base?base+1:path;
}

static const multicall_applet*find(const multicall_applet*applets,const char*name){
	for(size_t i=0;applets[i].name;i++)
		if(!strcmp(applets[i].name,name))return &applets[i];
	return NULL;
}

static void list(const multicall_applet*applets){
	for(size_t i=0;applets[i].name;i++)puts(applets[i].name);
}

static void names(const multicall_applet*applets){
	size_t i;
	for(i=0;applets[i].name;i++)
		printf("%s%s",applets[i].name,applets[i+1].name?" ":"\n");
	if(!i)putchar('\n');
}

static void usage(const char*binary,const multicall_applet*applets){
	printf("Usage: %s APPLET [ARGUMENT...]\n"
	       "       %s --help [APPLET]\n"
	       "       %s --list\n\n"
	       "Available applets:\n",binary,binary,binary);
	names(applets);
}

int multicall_main(const char*binary,const char*fallback,int argc,char**argv,
	const multicall_applet*applets){
	const char*name=basename_of(argv[0]);
	const multicall_applet*applet;
	if(!strcmp(name,binary)){
		if(argc==2&&!strcmp(argv[1],"--list")){list(applets);return 0;}
		if(argc==2&&(!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h"))){
			usage(binary,applets);return 0;
		}
		if(argc==3&&(!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h"))&&
			find(applets,argv[2])){
			char*help_argv[]={(char*)argv[2],(char*)"--help",NULL};
			return find(applets,argv[2])->fn(2,help_argv);
		}
		applet=argc>1?find(applets,argv[1]):NULL;
		if(applet)name=argv[1],argv++,argc--;
		else if(fallback)name=fallback;
		else{
			printf("%s: unknown applet '%s'\n",binary,argc>1?argv[1]:"");
			return 127;
		}
	}else applet=find(applets,name);
	if(!applet&&fallback&&!strcmp(name,fallback))applet=find(applets,name);
	if(!applet){
		printf("%s: unknown applet '%s'\n",binary,name);
		return 127;
	}
	prctl(PR_SET_NAME,(unsigned long)applet->name,0UL,0UL,0UL);
	return applet->fn(argc,argv);
}

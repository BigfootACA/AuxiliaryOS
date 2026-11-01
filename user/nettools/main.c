/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<sys/auxv.h>

static int applet_compare(const void*a,const void*b){
	const net_applet*const*first=a,*const*second=b;
	return strcmp((*first)->name,(*second)->name);
}

static size_t applets(const net_applet**items,size_t capacity){
	size_t count=0;
	USER_INITDATA_FOREACH(USER_INITDATA_NET_APPLET,item)
		if(count<capacity)items[count++]=item->value;
	qsort(items,count,sizeof(*items),applet_compare);
	return count;
}

static const net_applet *find(const char *name){
	USER_INITDATA_FOREACH(USER_INITDATA_NET_APPLET,item){
		const net_applet*applet=item->value;
		if(!strcmp(name,applet->name))return applet;
	}
	return NULL;
}

static void help(void){
	const net_applet**items;
	size_t count=0;
	USER_INITDATA_FOREACH(USER_INITDATA_NET_APPLET,item)(void)item,count++;
	if(!(items=malloc(count*sizeof(*items))))return;
	count=applets(items,count);
	printf("Usage: nettools APPLET [ARGUMENT...]\n"
	       "       nettools --help\n\n"
	       "Network utilities:");
	for(size_t i=0;i<count;i++)printf(" %s",items[i]->name);
	putchar('\n');
	free(items);
}

static void list(void){
	const net_applet**items;
	size_t count=0;
	USER_INITDATA_FOREACH(USER_INITDATA_NET_APPLET,item)(void)item,count++;
	if(!(items=malloc(count*sizeof(*items))))return;
	count=applets(items,count);
	for(size_t i=0;i<count;i++)puts(items[i]->name);
	free(items);
}

int main(int argc,char **argv){
	const char *name=net_basename(argv[0]);
	const net_applet *applet;
	char**applet_argv=argv;
	int applet_argc=argc;
	if(!strcmp(name,"nettools")){
		if(argc<2){help();return 1;}
		if(!strcmp(argv[1],"--help")||!strcmp(argv[1],"-h")){help();return 0;}
		if(!strcmp(argv[1],"--list")){list();return 0;}
		if(argc==3&&!strcmp(argv[1],"--httpd-script-worker")){
			char*end=NULL;
			long fd=strtol(argv[2],&end,10);
			if(getauxval(AT_SECURE))return 126;
			if(!*argv[2]||*end||fd<3||fd>INT_MAX)return 2;
			return httpd_script_worker_main((int)fd);
		}
		name=argv[1];
		applet_argv=argv+1;
		applet_argc=argc-1;
	}
	applet=find(name);
	if(!applet){net_error("unknown applet '%s'",name);return 127;}
	net_program=applet->name;
	return applet->fn(applet_argc,applet_argv);
}

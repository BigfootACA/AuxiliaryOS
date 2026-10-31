/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ipcbus-common.h"
#include<getopt.h>

static void clk_usage(void){
	puts("Usage: clk [summary] [OPTION]... [CLOCK]\n"
	     "Display provider clock state from /kernel/soc/clock.\n\n"
	     "  -n, --noheadings      omit the header\n"
	     "  -h, --help            display this help");
}

static char*view_string(ipcbus_view view,const char*key){
	const char*text=ipcbus_view_string(ipcbus_view_get(view,key),NULL);
	return text?strdup(text):NULL;
}

static int clk_show(int bus,const char*path,bool headings,bool*listed,
	const char*requested){
	ipcbus_result info={0},state={0};
	char*name=NULL,*parent=NULL,*provider=NULL;
	int64_t rate=0,enable=0,prepare=0,clock_id=0;
	bool incomplete=false,match;
	const char*basename=ktool_basename(path);
	int r=0;
	if(ipcbus_read_property(bus,path,"Info",&info)<0){
		ktool_error("%s: %s",path,strerror(errno));
		return 1;
	}
	name=view_string(info.value,"name");
	provider=view_string(info.value,"provider");
	if(!name||!provider||!ipcbus_view_int(ipcbus_view_get(info.value,
	   "clock_id"),&clock_id))incomplete=true;
	match=!requested||(name&&!strcmp(name,requested))||
		!strcmp(basename,requested);
	if(!match)goto done;
	if(ipcbus_read_property(bus,path,"State",&state)<0){
		ktool_error("%s: %s",path,strerror(errno));
		r=1;
		goto done;
	}
	if(!ipcbus_view_int(ipcbus_view_get(state.value,"rate_hz"),&rate)||
	   !ipcbus_view_int(ipcbus_view_get(state.value,"enable_count"),&enable)||
	   !ipcbus_view_int(ipcbus_view_get(state.value,"prepare_count"),&prepare))
		incomplete=true;
	parent=view_string(state.value,"parent");
	if(headings&&!*listed)
		puts("CLOCK                            PROVIDER          ENABLE PREPARE         RATE PARENT");
	printf("%-32s %-16s %6lld %7lld %12lld %s%s\n",
		name?:basename,provider?:"unavailable",(long long)enable,
		(long long)prepare,(long long)rate,parent?:"-",
		incomplete?" (incomplete)":"");
	*listed=true;
done:
	ipcbus_result_release(bus,&state);
	ipcbus_result_release(bus,&info);
	free(name);
	free(provider);
	free(parent);
	(void)clock_id;
	return r;
}

int clk_main(int argc,char**argv){
	static const struct option long_options[]={
		{"noheadings",no_argument,NULL,'n'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*requested=NULL;
	char**paths=NULL;
	size_t count=0;
	bool headings=true,listed=false,incomplete=false;
	int option,bus,r=0;
	optind=0;
	while((option=getopt_long(argc,argv,"nh",long_options,NULL))!=-1)
		switch(option){
			case 'n':headings=false;break;
			case 'h':clk_usage();return 0;
			default:clk_usage();return 1;
		}
	if(optind<argc&&!strcmp(argv[optind],"summary"))optind++;
	if(optind<argc)requested=argv[optind++];
	if(optind!=argc){clk_usage();return 1;}
	if((bus=ktool_ipcbus_open())<0){ktool_perror("ipcbus");return 1;}
	if(ktool_ipcbus_paths(bus,"/kernel/soc/clock",&paths,&count)<0){
		if(errno!=ENOENT||requested){ktool_perror("/kernel/soc/clock");r=1;}
		goto done;
	}
	for(size_t i=0;i<count;i++){
		int status=clk_show(bus,paths[i],headings&&!listed,&listed,requested);
		if(status)incomplete=true;
	}
	if(requested&&!listed){ktool_error("clock '%s' not found",requested);r=1;}
done:
	ktool_ipcbus_free_paths(paths,count);
	ktool_ipcbus_close(bus);
	return r||incomplete?1:0;
}

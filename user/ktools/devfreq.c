/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ipcbus-common.h"

static void devfreq_usage(void){
	puts("Usage: devfreq [status] [DEVICE]\n"
	     "Display devfreq devices and their current limits.\n\n"
	     "  -n, --noheadings       omit the header\n"
	     "  -h, --help             display this help\n\n"
	     "DEVICE is deviceN, as shown by devfreq.");
}

static int devfreq_show(int bus,const char*path,bool headings){
	char cur[32],minimum[32],maximum[32];
	char*governor;
	int64_t cur_hz=0,min_hz=0,max_hz=0;
	if(ktool_ipcbus_read_int(bus,path,"CurFreq",&cur_hz)<0)return errno;
	if(ktool_ipcbus_read_int(bus,path,"MinFreq",&min_hz)<0)return errno;
	if(ktool_ipcbus_read_int(bus,path,"MaxFreq",&max_hz)<0)return errno;
	if(!(governor=ktool_ipcbus_read_string(bus,path,"Governor")))return errno;
	if(headings)printf("%-16s %-12s %-12s %-12s %s\n","DEVICE","CUR","MIN","MAX","GOVERNOR");
	printf("%-16s %-12s %-12s %-12s %s\n",ktool_basename(path),
		ktool_ipcbus_hz(cur,sizeof(cur),cur_hz),
		ktool_ipcbus_hz(minimum,sizeof(minimum),min_hz),
		ktool_ipcbus_hz(maximum,sizeof(maximum),max_hz),governor);
	free(governor);
	return 0;
}

int devfreq_main(int argc,char**argv){
	static const struct option long_options[]={
		{"noheadings",no_argument,NULL,'n'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*selected=NULL;
	bool headings=true;
	int option,bus,r=0;
	optind=0;
	while((option=getopt_long(argc,argv,"nh",long_options,NULL))!=-1)
		switch(option){
			case 'n':headings=false;break;
			case 'h':devfreq_usage();return 0;
			default:devfreq_usage();return 1;
		}
	if(optind<argc&&!strcmp(argv[optind],"status"))optind++;
	if(optind<argc)selected=argv[optind++];
	if(optind!=argc){devfreq_usage();return 1;}
	if((bus=ktool_ipcbus_open())<0){ktool_perror("ipcbus");return 1;}
	if(selected){
		char path[KTOOL_PATH_MAX];
		if(selected[0]=='/')snprintf(path,sizeof(path),"%s",selected);
		else snprintf(path,sizeof(path),"/kernel/devfreq/%s",selected);
		r=devfreq_show(bus,path,headings);
		if(r)ktool_error("%s: %s",selected,strerror(r));
	}else{
		char**paths=NULL;
		size_t count=0;
		bool first=true;
		/* A listing prefix must be a whole path; deviceN is matched here. */
		if(ktool_ipcbus_paths(bus,"/kernel/devfreq",&paths,&count)<0)r=errno;
		else for(size_t i=0;i<count&&!r;i++){
			if(!ktool_ipcbus_path_index(paths[i],"/kernel/devfreq/device",NULL))continue;
			r=devfreq_show(bus,paths[i],headings&&first);
			first=false;
		}
		ktool_ipcbus_free_paths(paths,count);
		if(r)ktool_error("devfreq: %s",strerror(r));
	}
	ktool_ipcbus_close(bus);
	return r?1:0;
}

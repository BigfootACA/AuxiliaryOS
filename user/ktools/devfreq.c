/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ipcbus-common.h"
#include"../powerd/client.h"

static void devfreq_usage(void){
	puts("Usage: devfreq [status] [DEVICE]\n"
	     "Display devfreq devices and their current limits.\n\n"
	     "  -n, --noheadings       omit the header\n"
	     "  -h, --help             display this help\n\n"
	     "DEVICE is deviceN, as shown by devfreq.");
}

static int devfreq_show(ipcbus_view row,const char*id,bool headings){
	char cur[32],minimum[32],maximum[32];
	const char*governor;
	int64_t cur_hz=0,min_hz=0,max_hz=0;
	if(!ipcbus_view_int(ipcbus_view_get(row,"CurFreq"),&cur_hz)||
	   !ipcbus_view_int(ipcbus_view_get(row,"MinFreq"),&min_hz)||
	   !ipcbus_view_int(ipcbus_view_get(row,"MaxFreq"),&max_hz)||
	   !(governor=ipcbus_view_string(ipcbus_view_get(row,"Governor"),NULL)))return EPROTO;
	if(headings)printf("%-16s %-12s %-12s %-12s %s\n","DEVICE","CUR","MIN","MAX","GOVERNOR");
	printf("%-16s %-12s %-12s %-12s %s\n",id,
		ktool_ipcbus_hz(cur,sizeof(cur),cur_hz),
		ktool_ipcbus_hz(minimum,sizeof(minimum),min_hz),
		ktool_ipcbus_hz(maximum,sizeof(maximum),max_hz),governor);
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
	ipcbus_result res={0};
	bool found=false;
	r=power_list(bus,"/system/power",true,&res);
	for(size_t i=0;!r&&i<ipcbus_view_count(res.value);i++){
		ipcbus_view row=ipcbus_view_at(res.value,i);
		const char*id=ipcbus_view_string(ipcbus_view_get(row,"id"),NULL);
		if(!id||(selected&&strcmp(ktool_basename(selected),id)))continue;
		r=devfreq_show(row,id,headings&&!found);
		found=true;
	}
	ipcbus_result_release(bus,&res);
	if(selected&&!found&&!r)r=ENOENT;
	if(r)ktool_error("devfreq: %s",strerror(r));
	ktool_ipcbus_close(bus);
	return r?1:0;
}

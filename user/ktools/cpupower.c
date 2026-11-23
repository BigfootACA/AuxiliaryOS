/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ipcbus-common.h"
#include"../powerd/client.h"

static void cpupower_usage(void){
	puts("Usage: cpupower info | frequency-info [-c CPU]\n"
	     "       cpupower frequency-set [-c CPU] [-d MIN] [-u MAX] [-f FREQ] [-g GOV]\n\n"
	     "  -c, --cpu CPU          CPU or policy number (all for frequency-set)\n"
	     "  -d, --min FREQ         set the minimum frequency\n"
	     "  -u, --max FREQ         set the maximum frequency\n"
	     "  -f, --freq FREQ        set both limits to FREQ\n"
	     "  -g, --governor GOV     select a governor\n"
	     "  -h, --help             display this help\n\n"
	     "FREQ accepts Hz, kHz, MHz or GHz suffixes.");
}

static int cpupower_show(ipcbus_view row,unsigned cpu){
	char cur[32],minimum[32],maximum[32];
	const char*governor,*available;
	int64_t cur_hz=0,min_hz=0,max_hz=0;
	if(!ipcbus_view_int(ipcbus_view_get(row,"CurFreq"),&cur_hz)||
	   !ipcbus_view_int(ipcbus_view_get(row,"MinFreq"),&min_hz)||
	   !ipcbus_view_int(ipcbus_view_get(row,"MaxFreq"),&max_hz)||
	   !(governor=ipcbus_view_string(ipcbus_view_get(row,"Governor"),NULL)))return EPROTO;
	available=ipcbus_view_string(ipcbus_view_get(row,"AvailableGovernors"),NULL);
	printf("analyzing CPU %u:\n",cpu);
	printf("  driver: qcom-cpufreq\n");
	printf("  current policy: frequency should be within %s and %s.\n",
		ktool_ipcbus_hz(minimum,sizeof(minimum),min_hz),
		ktool_ipcbus_hz(maximum,sizeof(maximum),max_hz));
	printf("                  The governor \"%s\" may decide which speed to use\n",governor);
	printf("                  within this range.\n");
	printf("  current CPU frequency: %s\n",
		ktool_ipcbus_hz(cur,sizeof(cur),cur_hz));
	if(available)printf("  available governors: %s\n",available);
	else printf("  available governors: performance powersave schedutil\n");
	return 0;
}

static int cpupower_set(int bus,ipcbus_view row,const char*id,const char*governor,
	int64_t minimum,int64_t maximum,bool have_min,bool have_max){
	int r;
	if(governor&&(r=power_set(bus,"/system/power",false,id,governor,0,0)))return r;
	if(!have_min&&!have_max)return 0;
	if(!have_min&&!ipcbus_view_int(ipcbus_view_get(row,"MinFreq"),&minimum))return EPROTO;
	if(!have_max&&!ipcbus_view_int(ipcbus_view_get(row,"MaxFreq"),&maximum))return EPROTO;
	return power_set(bus,"/system/power",false,id,NULL,minimum,maximum);
}

static int cpupower_all(int bus,int mode,const char*governor,int64_t minimum,
	int64_t maximum,bool have_min,bool have_max,unsigned selected){
	ipcbus_result res={0};
	bool found=false;
	int r=power_list(bus,"/system/power",false,&res);
	for(size_t i=0;!r&&i<ipcbus_view_count(res.value);i++){
		ipcbus_view row=ipcbus_view_at(res.value,i);
		const char*id=ipcbus_view_string(ipcbus_view_get(row,"id"),NULL);
		unsigned cpu;
		if(!ktool_ipcbus_path_index(id,"policy",&cpu)||(selected!=UINT_MAX&&selected!=cpu))continue;
		found=true;
		r=mode?cpupower_set(bus,row,id,governor,minimum,maximum,have_min,have_max):cpupower_show(row,cpu);
	}
	ipcbus_result_release(bus,&res);
	return !r&&!found&&selected!=UINT_MAX?ENOENT:r;
}

int cpupower_main(int argc,char**argv){
	static const struct option long_options[]={
		{"cpu",required_argument,NULL,'c'},
		{"min",required_argument,NULL,'d'},
		{"max",required_argument,NULL,'u'},
		{"freq",required_argument,NULL,'f'},
		{"governor",required_argument,NULL,'g'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*command,*governor=NULL;
	unsigned selected=UINT_MAX;
	int64_t minimum=0,maximum=0;
	bool have_min=false,have_max=false;
	int option,bus,r;
	optind=0;
	while((option=getopt_long(argc,argv,"c:d:u:f:g:h",long_options,NULL))!=-1)
		switch(option){
			case 'c':
				if(!strcmp(optarg,"all"))selected=UINT_MAX;
				else{
					unsigned long long cpu;
					if(!ktool_parse_u64(optarg,&cpu,10)||cpu>255){
						ktool_error("invalid CPU '%s'",optarg);return 1;
					}
					selected=(unsigned)cpu;
				}
			break;
			case 'd':
				if(!ktool_ipcbus_parse_hz(optarg,&minimum)){
					ktool_error("invalid frequency '%s'",optarg);return 1;
				}
				have_min=true;
			break;
			case 'u':
				if(!ktool_ipcbus_parse_hz(optarg,&maximum)){
					ktool_error("invalid frequency '%s'",optarg);return 1;
				}
				have_max=true;
			break;
			case 'f':
				if(!ktool_ipcbus_parse_hz(optarg,&minimum)){
					ktool_error("invalid frequency '%s'",optarg);return 1;
				}
				maximum=minimum,have_min=have_max=true;
			break;
			case 'g':governor=optarg;break;
			case 'h':cpupower_usage();return 0;
			default:cpupower_usage();return 1;
		}
	if(optind>=argc){cpupower_usage();return 1;}
	command=argv[optind++];
	if(!strcmp(command,"info"))command="frequency-info";
	if(optind!=argc||(strcmp(command,"frequency-info")&&strcmp(command,"frequency-set"))){
		cpupower_usage();return 1;
	}
	if(!strcmp(command,"frequency-info")&&(have_min||have_max||governor)){
		cpupower_usage();return 1;
	}
	if((bus=ktool_ipcbus_open())<0){ktool_perror("ipcbus");return 1;}
	r=cpupower_all(bus,strcmp(command,"frequency-set")==0,governor,minimum,maximum,
		have_min,have_max,selected);
	if(r)ktool_error("%s: %s",command,strerror(r));
	ktool_ipcbus_close(bus);
	return r?1:0;
}

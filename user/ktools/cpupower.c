/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ipcbus-common.h"

static void cpupower_usage(void){
	puts("Usage: cpupower frequency-info [-c CPU]\n"
	     "       cpupower frequency-set [-c CPU] [-d MIN] [-u MAX] [-f FREQ] [-g GOV]\n\n"
	     "  -c, --cpu CPU          CPU or policy number (all for frequency-set)\n"
	     "  -d, --min FREQ         set the minimum frequency\n"
	     "  -u, --max FREQ         set the maximum frequency\n"
	     "  -f, --freq FREQ        set both limits to FREQ\n"
	     "  -g, --governor GOV     select a governor\n"
	     "  -h, --help             display this help\n\n"
	     "FREQ accepts Hz, kHz, MHz or GHz suffixes.");
}

static int cpupower_path(char*path,size_t size,unsigned cpu){
	int used=snprintf(path,size,"/kernel/cpufreq/policy%u",cpu);
	return used<0||(size_t)used>=size?ENAMETOOLONG:0;
}

static int cpupower_show(int bus,unsigned cpu){
	char path[KTOOL_PATH_MAX],cur[32],minimum[32],maximum[32];
	char*governor,*available;
	int64_t cur_hz=0,min_hz=0,max_hz=0;
	int r;
	if((r=cpupower_path(path,sizeof(path),cpu)))return r;
	if(ktool_ipcbus_read_int(bus,path,"CurFreq",&cur_hz)<0)return errno;
	if(ktool_ipcbus_read_int(bus,path,"MinFreq",&min_hz)<0)return errno;
	if(ktool_ipcbus_read_int(bus,path,"MaxFreq",&max_hz)<0)return errno;
	if(!(governor=ktool_ipcbus_read_string(bus,path,"Governor")))return errno;
	available=ktool_ipcbus_read_string(bus,path,"AvailableGovernors");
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
	free(available),free(governor);
	return 0;
}

static int cpupower_set(int bus,unsigned cpu,const char*governor,
	int64_t minimum,int64_t maximum,bool have_min,bool have_max){
	char path[KTOOL_PATH_MAX];
	int r;
	if((r=cpupower_path(path,sizeof(path),cpu)))return r;
	if(governor&&(r=ktool_ipcbus_write_string(bus,path,"Governor",governor)))return r;
	if(have_min&&(r=ktool_ipcbus_write_int(bus,path,"MinFreq",minimum)))return r;
	if(have_max&&(r=ktool_ipcbus_write_int(bus,path,"MaxFreq",maximum)))return r;
	return 0;
}

static int cpupower_all(int bus,int mode,const char*governor,int64_t minimum,
	int64_t maximum,bool have_min,bool have_max,unsigned selected){
	char**paths=NULL;
	size_t count=0;
	int r=0;
	if(selected!=UINT_MAX)return mode?cpupower_set(bus,selected,governor,
		minimum,maximum,have_min,have_max):cpupower_show(bus,selected);
	/* A listing prefix must be a whole path; policyN is matched below. */
	if(ktool_ipcbus_paths(bus,"/kernel/cpufreq",&paths,&count)<0)return errno;
	for(size_t i=0;i<count&&!r;i++){
		unsigned cpu;
		if(!ktool_ipcbus_path_index(paths[i],"/kernel/cpufreq/policy",&cpu))continue;
		r=mode?cpupower_set(bus,cpu,governor,minimum,maximum,have_min,have_max):
			cpupower_show(bus,cpu);
	}
	ktool_ipcbus_free_paths(paths,count);
	return r;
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

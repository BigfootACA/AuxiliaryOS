/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include<getopt.h>

static void thermal_usage(void){
	puts("Usage: thermal [OPTION]...\n"
	     "Display thermal zones and cooling devices.\n\n"
	     "  -n, --noheadings      omit field names\n"
	     "  -r, --raw             print temperatures in millidegrees\n"
	     "  -j, --json            write JSON\n"
	     "      --sysroot DIR     read sysfs below DIR\n"
	     "  -h, --help            display this help");
}

static void json_string(const char*text){
	putchar('"');
	for(;text&&*text;text++){
		if(*text=='"'||*text=='\\')putchar('\\');
		unsigned char byte=(unsigned char)*text;
		if(byte<0x20||byte>=0x7f)printf("\\u%04x",byte);
		else putchar(byte);
	}
	putchar('"');
}

static char*read_text(const char*dir,const char*name){
	char path[KTOOL_PATH_MAX];
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return NULL;
	return ktool_sysfs_read(path,NULL);
}

static bool unavailable;

static void trim(char*text){
	char*start=text,*end;
	if(!text)return;
	while(isspace((unsigned char)*start))start++;
	end=start+strlen(start);
	while(end>start&&isspace((unsigned char)end[-1]))*--end=0;
	if(start!=text)memmove(text,start,strlen(start)+1);
}

static int thermal_zone(const char*name,bool headings,bool raw,bool json,bool first){
	char dir[KTOOL_PATH_MAX],path[KTOOL_PATH_MAX],*type;
	long long temp=0;
	bool have_temp;
	if(snprintf(dir,sizeof(dir),"/sys/class/thermal/%s",name)>=(int)sizeof(dir))return -1;
	type=read_text(dir,"type");
	trim(type);
	if(!type)unavailable=true;
	have_temp=false;
	if(snprintf(path,sizeof(path),"%s/temp",dir)<(int)sizeof(path))
		have_temp=ktool_sysfs_read_ll(path,&temp)==0;
	if(!have_temp)unavailable=true;
	if(json){
		if(!first)putchar(',');
		printf("{\"zone\":");
		json_string(name);
		printf(",\"type\":");
		json_string(type?:"unknown");
		if(have_temp)printf(",\"temp\":%lld}",temp);
		else fputs(",\"temp\":null}",stdout);
		free(type);
		return 0;
	}
	if(headings)puts("ZONE               TYPE                     TEMP");
	ktool_print_text(stdout,name);
	printf(" ");
	ktool_print_text(stdout,type?:"unknown");
	printf(" ");
	if(!have_temp)puts("unavailable");
	else if(raw)printf("%lld\n",temp);
	else if(temp<0)printf("-%lld.%03lld C\n",(-temp)/1000,(-temp)%1000);
	else printf("%lld.%03lld C\n",temp/1000,temp%1000);
	free(type);
	return 0;
}

static int cooling_device(const char*name,bool headings,bool json,bool first){
	char dir[KTOOL_PATH_MAX],*type;
	long long current=0,maximum=0;
	bool have_current=false,have_maximum=false;
	if(snprintf(dir,sizeof(dir),"/sys/class/thermal/%s",name)>=(int)sizeof(dir))return -1;
	type=read_text(dir,"type");
	trim(type);
	if(!type)unavailable=true;
	{
		char path[KTOOL_PATH_MAX];
		if(snprintf(path,sizeof(path),"%s/cur_state",dir)<(int)sizeof(path))
			have_current=ktool_sysfs_read_ll(path,&current)==0;
		if(snprintf(path,sizeof(path),"%s/max_state",dir)<(int)sizeof(path))
			have_maximum=ktool_sysfs_read_ll(path,&maximum)==0;
	}
	if(!have_current||!have_maximum)unavailable=true;
	if(json){
		if(!first)putchar(',');
		printf("{\"cooling_device\":");
		json_string(name);
		printf(",\"type\":");
		json_string(type?:"unknown");
		if(have_current)printf(",\"cur_state\":%lld",current);
		else fputs(",\"cur_state\":null",stdout);
		if(have_maximum)printf(",\"max_state\":%lld}",maximum);
		else fputs(",\"max_state\":null}",stdout);
	}else{
		if(headings)puts("COOLING            TYPE                     STATE");
		ktool_print_text(stdout,name);
		printf(" ");
		ktool_print_text(stdout,type?:"unknown");
		printf(" ");
		if(have_current&&have_maximum)printf("%lld/%lld\n",current,maximum);
		else puts("unavailable");
	}
	free(type);
	return 0;
}

int thermal_main(int argc,char**argv){
	static const struct option long_options[]={
		{"noheadings",no_argument,NULL,'n'},
		{"raw",no_argument,NULL,'r'},
		{"json",no_argument,NULL,'j'},
		{"sysroot",required_argument,NULL,256},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	bool headings=true,raw=false,json=false;
	char**names=NULL;
	size_t zones=0;
	size_t count=0;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"nrjh",long_options,NULL))!=-1)
		switch(option){
			case 'n':headings=false;break;
			case 'r':raw=true;break;
			case 'j':json=true;break;
			case 256:ktool_set_sysroot(optarg);break;
			case 'h':thermal_usage();return 0;
			default:thermal_usage();return 1;
	}
	if(optind!=argc){thermal_usage();return 1;}
	if(json)printf("{\"zones\":[");
	if(!(names=ktool_sysfs_list("/sys/class/thermal","thermal_zone",&count))){
		if(errno!=ENOENT){ktool_perror("/sys/class/thermal");status=1;goto done;}
	}else{
		for(size_t i=0;i<count;i++)
			if(thermal_zone(names[i],headings&&!i,raw,json,!i)<0)unavailable=true;
		zones=count;
		ktool_sysfs_free_list(names,count);
	}
	if(json)printf("],\"cooling_devices\":[");
	count=0;
	if(!(names=ktool_sysfs_list("/sys/class/thermal","cooling_device",&count))){
		if(errno!=ENOENT){ktool_perror("/sys/class/thermal");status=1;goto done;}
	}else{
		for(size_t i=0;i<count;i++)
			if(cooling_device(names[i],headings&&!zones&&!i,json,!i)<0)unavailable=true;
		ktool_sysfs_free_list(names,count);
	}
done:
	if(json)puts("]}");
	return status||unavailable?1:0;
}

/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<time.h>
#include"date_util.h"

typedef enum uptime_mode{
	UPTIME_NORMAL,
	UPTIME_PRETTY,
	UPTIME_SINCE,
}uptime_mode;

static int parse_uptime(int argc,char**argv,uptime_mode*mode){
	int i=1;
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		int j;
		if(option_end(argv[i])){i++;break;}
		if(!strcmp(argv[i],"--pretty")){*mode=UPTIME_PRETTY;i++;continue;}
		if(!strcmp(argv[i],"--since")){*mode=UPTIME_SINCE;i++;continue;}
		if(argv[i][1]=='-'){error_msg("unrecognized option '%s'",argv[i]);return -1;}
		for(j=1;argv[i][j];j++){
			if(argv[i][j]=='p')*mode=UPTIME_PRETTY;
			else if(argv[i][j]=='s')*mode=UPTIME_SINCE;
			else{error_msg("invalid option -- '%c'",argv[i][j]);return -1;}
		}
		i++;
	}
	if(i!=argc){error_msg("extra operand '%s'",argv[i]);return -1;}
	return 0;
}

static int pretty_part(
	char*buffer,size_t size,size_t*used,long long value,const char*unit,bool*first
){
	int n;
	if(value==0)return 0;
	n=(int)snprintf(
		buffer+*used,size-*used,"%s%lld %s%s",
		*first?"":", ",value,unit,value==1?"":"s"
	);
	if(n<0||(size_t)n>=size-*used)return -1;
	*used+=(size_t)n;
	*first=false;
	return 0;
}

static int print_pretty(time_t seconds){
	long long minutes=seconds/60,weeks,days,hours;
	char line[160]="up ";
	size_t used=3;
	bool first=true;
	weeks=minutes/(7*24*60);
	days=minutes/(24*60)%7;
	hours=minutes/60%24;
	minutes%=60;
	if(pretty_part(line,sizeof(line),&used,weeks,"week",&first)<0||
	   pretty_part(line,sizeof(line),&used,days,"day",&first)<0||
	   pretty_part(line,sizeof(line),&used,hours,"hour",&first)<0||
	   pretty_part(line,sizeof(line),&used,minutes,"minute",&first)<0)return -1;
	if(first){
		strlcpy(line+used,"0 minutes",sizeof(line)-used);
		used+=9;
	}
	if(used+1>=sizeof(line))return -1;
	line[used++]='\n';
	return full_write(1,line,used);
}

int uptime_main(int argc,char**argv){
	long long days,hours,minutes;
	timespec realtime={0},boottime;
	char clock[32],duration[128],line[192];
	uptime_mode mode=UPTIME_NORMAL;
	int n;
	if(parse_uptime(argc,argv,&mode)<0)return 1;
	if(clock_gettime(CLOCK_BOOTTIME,&boottime)<0||
	   (mode!=UPTIME_PRETTY&&clock_gettime(CLOCK_REALTIME,&realtime)<0)){
		perror_msg(NULL);
		return 1;
	}
	if(mode==UPTIME_PRETTY){
		if(print_pretty(boottime.tv_sec)<0){perror_msg(NULL);return 1;}
		return 0;
	}
	if(mode==UPTIME_SINCE){
		timespec started={
			.tv_sec=realtime.tv_sec-boottime.tv_sec,
			.tv_nsec=realtime.tv_nsec-boottime.tv_nsec,
		};
		if(started.tv_nsec<0){started.tv_sec--;started.tv_nsec+=1000000000L;}
		if(date_format_time(
			line,sizeof(line),"%Y-%m-%d %H:%M:%S",&started,false
		)!=0||full_write(1,line,strlen(line))<0||full_write(1,"\n",1)<0){
			perror_msg(NULL);return 1;
		}
		return 0;
	}
	if(date_format_time(clock,sizeof(clock),"%H:%M:%S",&realtime,false)!=0){
		perror_msg(NULL);
		return 1;
	}
	minutes=boottime.tv_sec/60;
	days=minutes/(24*60);
	hours=minutes/60%24;
	minutes%=60;
	if(days>0)n=(int)snprintf(
		duration,sizeof(duration),"up %lld day%s, %2lld:%02lld",
		days,days==1?"":"s",hours,minutes
	);
	else if(hours>0)n=(int)snprintf(
		duration,sizeof(duration),"up %2lld:%02lld",hours,minutes
	);
	else n=(int)snprintf(
		duration,sizeof(duration),"up %2lld min",minutes
	);
	if(n<0||(size_t)n>=sizeof(duration))return 1;
	n=(int)snprintf(line,sizeof(line)," %s %s\n",clock,duration);
	if(n<0||(size_t)n>=sizeof(line)||full_write(1,line,(size_t)n)<0){
		perror_msg(NULL);
		return 1;
	}
	return 0;
}

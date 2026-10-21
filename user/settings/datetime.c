/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"datetime.h"
#include<stdbool.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/time.h>

/* Every zone in use today, as offsets; summer time is left to TZ set by hand. */
static const int16_t settings_datetime_zones[]={
	-720,-660,-600,-570,-540,-480,-420,-360,-300,-240,-210,-180,-120,-60,
	0,60,120,180,210,240,270,300,330,345,360,390,420,480,525,540,570,600,
	630,660,720,765,780,840,
};

size_t settings_datetime_zone_count(void){
	return sizeof(settings_datetime_zones)/sizeof(settings_datetime_zones[0]);
}

int32_t settings_datetime_zone_at(size_t index){
	if(index>=settings_datetime_zone_count())return 0;
	return settings_datetime_zones[index];
}

void settings_datetime_zone_label(int32_t minutes,char*text,size_t size){
	int32_t magnitude=minutes<0?-minutes:minutes;
	if(!text||!size)return;
	snprintf(text,size,"UTC%c%02d:%02d",minutes<0?'-':'+',(int)(magnitude/60),(int)(magnitude%60));
}

int settings_datetime_zone_tz(int32_t minutes,char*text,size_t size){
	int32_t magnitude=minutes<0?-minutes:minutes;
	char east=minutes<0?'-':'+',west=minutes<0?'+':'-';
	int used;
	if(!text||!size||magnitude>24*60){errno=EINVAL;return -1;}
	/* TZ counts hours west of UTC, so the sign is the opposite of the name's. */
	if(!minutes)used=snprintf(text,size,"UTC0");
	else if(magnitude%60)used=snprintf(
		text,size,"<%c%02d%02d>%c%d:%02d",east,(int)(magnitude/60),(int)(magnitude%60),
		west,(int)(magnitude/60),(int)(magnitude%60)
	);
	else used=snprintf(text,size,"<%c%02d>%c%d",east,(int)(magnitude/60),west,(int)(magnitude/60));
	if(used<0||(size_t)used>=size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int settings_datetime_current_zone(int32_t*minutes){
	struct tm local;
	time_t now=time(NULL);
	if(!minutes){errno=EINVAL;return -1;}
	if(!localtime_r(&now,&local))return -1;
	*minutes=(int32_t)(local.tm_gmtoff/60);
	return 0;
}

int settings_datetime_set_zone(const char*path,int32_t minutes){
	char text[SETTINGS_DATETIME_ZONE_TEXT_MAX+1],temporary[256];
	size_t length;
	bool written;
	int fd,saved;
	if(!path){errno=EINVAL;return -1;}
	if(settings_datetime_zone_tz(minutes,text,sizeof(text)-1)<0)return -1;
	length=strlen(text);
	text[length++]='\n';
	if((size_t)snprintf(temporary,sizeof(temporary),"%s.XXXXXX",path)>=sizeof(temporary)){
		errno=ENAMETOOLONG;
		return -1;
	}
	if((fd=mkostemp(temporary,O_CLOEXEC))<0)return -1;
	errno=0;
	written=write(fd,text,length)==(ssize_t)length;
	saved=errno?:EIO;
	if(close(fd)<0&&written)written=false,saved=errno;
	if(!written){
		unlink(temporary);
		errno=saved;
		return -1;
	}
	if(rename(temporary,path)<0){
		saved=errno;
		unlink(temporary);
		errno=saved;
		return -1;
	}
	tzset();
	return 0;
}

int settings_datetime_shift(int64_t seconds){
	struct timespec now;
	if(clock_gettime(CLOCK_REALTIME,&now)<0)return -1;
	now.tv_sec+=seconds;
	return clock_settime(CLOCK_REALTIME,&now);
}

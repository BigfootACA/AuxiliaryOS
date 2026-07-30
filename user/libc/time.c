/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>
#include<errno.h>
#include<time.h>
#include<syscall.h>

#define SYS_clock_gettime 113

static bool leap_year(int64_t year){
	return year%4==0&&(year%100!=0||year%400==0);
}

static void civil_from_days(
	int64_t days,int64_t*year,unsigned*month,unsigned*day
){
	int64_t era,yoe,y,doe,doy,mp;
	days+=719468;
	era=(days>=0?days:days-146096)/146097;
	doe=days-era*146097;
	yoe=(doe-doe/1460+doe/36524-doe/146096)/365;
	y=yoe+era*400;
	doy=doe-(365*yoe+yoe/4-yoe/100);
	mp=(5*doy+2)/153;
	*day=(unsigned)(doy-(153*mp+2)/5+1);
	*month=(unsigned)(mp+(mp<10?3:-9));
	*year=y+(*month<=2);
}

int clock_gettime(clockid_t id,struct timespec*ts){
	intn_t r=syscall(SYS_clock_gettime,(uintn_t)(intn_t)id,(uintn_t)ts);
	if(r<0){errno=(int)-r;return -1;}
	errno=0;
	return 0;
}

time_t time(time_t*result){
	struct timespec now;
	if(clock_gettime(CLOCK_REALTIME,&now)<0)return (time_t)-1;
	if(result)*result=now.tv_sec;
	return now.tv_sec;
}

double difftime(time_t end,time_t begin){
	return (double)end-(double)begin;
}

struct tm*gmtime_r(const time_t*value,struct tm*result){
	static const int before_month[]={0,31,59,90,120,151,181,212,243,273,304,334};
	int64_t seconds,days,remain,year;
	unsigned month,day;
	if(unlikely(!value||!result)){errno=EINVAL;return NULL;}
	seconds=*value;
	days=seconds/86400;
	remain=seconds%86400;
	if(remain<0){remain+=86400;days--;}
	civil_from_days(days,&year,&month,&day);
	if(year-1900<INT_MIN||year-1900>INT_MAX){errno=EOVERFLOW;return NULL;}
	memzero(result,sizeof(*result));
	result->tm_hour=(int)(remain/3600);
	result->tm_min=(int)(remain%3600/60);
	result->tm_sec=(int)(remain%60);
	result->tm_year=(int)(year-1900);
	result->tm_mon=(int)month-1;
	result->tm_mday=(int)day;
	result->tm_yday=before_month[month-1]+(int)day-1;
	if(month>2&&leap_year(year))result->tm_yday++;
	result->tm_wday=(int)((days+4)%7);
	if(result->tm_wday<0)result->tm_wday+=7;
	result->tm_isdst=0;
	errno=0;
	return result;
}

/* No timezone database is present yet, so the system local zone is UTC. */
struct tm*localtime_r(const time_t*value,struct tm*result){
	return gmtime_r(value,result);
}

struct tm*gmtime(const time_t*value){
	static struct tm result;
	return gmtime_r(value,&result);
}

struct tm*localtime(const time_t*value){
	static struct tm result;
	return localtime_r(value,&result);
}

char*asctime_r(const struct tm*time,char*buffer){
	static const char*const weekdays[]={"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
	static const char*const months[]={"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
	int64_t year;
	if(unlikely(!time||!buffer||time->tm_wday<0||time->tm_wday>6||
	   time->tm_mon<0||time->tm_mon>11)){
		errno=EINVAL;
		return NULL;
	}
	year=time->tm_year+1900;
	if(unlikely(year<0||year>9999)){errno=EOVERFLOW;return NULL;}
	snprintf(
		buffer,26,"%s %s %2d %02d:%02d:%02d %04d\n",
		weekdays[time->tm_wday],months[time->tm_mon],time->tm_mday,
		time->tm_hour,time->tm_min,time->tm_sec,(int)year
	);
	errno=0;
	return buffer;
}

char*asctime(const struct tm*time){
	static char buffer[26];
	return asctime_r(time,buffer);
}

char*ctime_r(const time_t*value,char*buffer){
	struct tm time;
	if(!localtime_r(value,&time))return NULL;
	return asctime_r(&time,buffer);
}

char*ctime(const time_t*value){
	static char buffer[26];
	return ctime_r(value,buffer);
}

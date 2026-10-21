/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<time.h>
#include<limits.h>
#include"date_util.h"

typedef struct date_fields{
	int year,month,day,hour,minute,second;
}date_fields;

static bool leap_year(int year){
	return year%4==0&&(year%100!=0||year%400==0);
}

static int month_days(int year,int month){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(month<1||month>12)return 0;
	return days[month-1]+(month==2&&leap_year(year));
}

static int64_t days_from_civil(int year,unsigned month,unsigned day){
	int era;
	unsigned yoe,doy,doe;
	year-=month<=2;
	era=(year>=0?year:year-399)/400;
	yoe=(unsigned)(year-era*400);
	doy=(153*(month+(month>2?-3:9))+2)/5+day-1;
	doe=yoe*365+yoe/4-yoe/100+doy;
	return (int64_t)era*146097+(int64_t)doe-719468;
}

/* Fields name a wall-clock time: UTC with -u, else the local zone's. */
static int build_time(const date_fields*f,bool utc,timespec*result){
	int64_t days;
	if(f->year<0||f->year>9999||f->month<1||f->month>12||
	   f->day<1||f->day>month_days(f->year,f->month)||
	   f->hour<0||f->hour>23||f->minute<0||f->minute>59||
	   f->second<0||f->second>60)RET(EINVAL);
	days=days_from_civil(f->year,(unsigned)f->month,(unsigned)f->day);
	result->tv_sec=days*86400+(int64_t)f->hour*3600+
		(int64_t)f->minute*60+f->second;
	result->tv_nsec=0;
	if(!utc){
		struct tm local={
			.tm_year=f->year-1900,.tm_mon=f->month-1,.tm_mday=f->day,
			.tm_hour=f->hour,.tm_min=f->minute,.tm_sec=f->second,.tm_isdst=-1,
		};
		time_t value=mktime(&local);
		if(value==(time_t)-1&&errno)return errno;
		result->tv_sec=value;
	}
	RET(0);
}

static bool digits(const char**at,int count,int*out){
	int i,value=0;
	for(i=0;i<count;i++){
		if((*at)[i]<'0'||(*at)[i]>'9')return false;
		value=value*10+(*at)[i]-'0';
	}
	*at+=count;
	*out=value;
	return true;
}

static bool parse_hms(const char*text,date_fields*f){
	const char*at=text;
	if(!digits(&at,2,&f->hour)||*at++!=':'||
	   !digits(&at,2,&f->minute))return false;
	f->second=0;
	if(*at==':'){
		at++;
		if(!digits(&at,2,&f->second))return false;
	}
	return *at==0;
}

static int current_fields(const timespec*now,bool utc,date_fields*f){
	struct tm tm;
	if(!now)RET(EAGAIN);
	if(!(utc?gmtime_r(&now->tv_sec,&tm):localtime_r(&now->tv_sec,&tm)))return errno?:EINVAL;
	f->year=tm.tm_year+1900;
	f->month=tm.tm_mon+1;
	f->day=tm.tm_mday;
	f->hour=f->minute=f->second=0;
	RET(0);
}

static int parse_known(const char*text,const timespec*now,bool utc,timespec*result){
	const char*at=text;
	date_fields f={0};
	size_t len=strlen(text);
	if(text[0]=='@'){
		char*end;
		long long epoch;
		int64_t nanoseconds=0,scale=100000000;
		bool negative=text[1]=='-',discarded=false;
		errno=0;
		epoch=strtoll(text+1,&end,10);
		if(errno||end==text+1)RET(EINVAL);
		if(*end=='.'){
			const char*fraction=++end;
			if(!isdigit((unsigned char)*fraction))RET(EINVAL);
			while(isdigit((unsigned char)*end)){
				if(scale){nanoseconds+=(int64_t)(*end-'0')*scale;scale/=10;}
				else if(*end!='0')discarded=true;
				end++;
			}
		}
		if(*end)RET(EINVAL);
		if(negative&&(nanoseconds||discarded)){
			if(epoch==LONG_LONG_MIN)RET(EOVERFLOW);
			epoch--;nanoseconds=1000000000-nanoseconds-(discarded?1:0);
		}
		result->tv_sec=(time_t)epoch;
		result->tv_nsec=nanoseconds;
		RET(0);
	}
	if(len>=10&&text[4]=='-'&&text[7]=='-'){
		if(!digits(&at,4,&f.year)||*at++!='-'||
		   !digits(&at,2,&f.month)||*at++!='-'||
		   !digits(&at,2,&f.day))RET(EINVAL);
		f.hour=f.minute=f.second=0;
		if(*at){
			if(*at!=' '&&*at!='T')RET(EINVAL);
			if(!parse_hms(at+1,&f))RET(EINVAL);
		}
		return build_time(&f,utc,result);
	}
	at=text;
	if(len>=11&&text[4]=='.'&&text[7]=='.'&&text[10]=='-'){
		if(!digits(&at,4,&f.year)||*at++!='.'||
		   !digits(&at,2,&f.month)||*at++!='.'||
		   !digits(&at,2,&f.day)||*at++!='-'||
		   !parse_hms(at,&f))RET(EINVAL);
		return build_time(&f,utc,result);
	}
	if((len==5||len==8)&&text[2]==':'){
		int r=current_fields(now,utc,&f);
		if(r!=0)return r;
		if(!parse_hms(text,&f))RET(EINVAL);
		return build_time(&f,utc,result);
	}
	RET(EINVAL);
}

static int parse_formatted(
	const char*text,const char*format,const timespec*now,bool utc,timespec*result
){
	const char*in=text,*fmt=format;
	date_fields f={.year=1970,.month=1,.day=1};
	if(now){
		int r=current_fields(now,utc,&f);
		if(r!=0)return r;
	}
	while(*fmt){
		int value;
		if(*fmt!='%'){
			if(*in++!=*fmt++)RET(EINVAL);
			continue;
		}
		fmt++;
		switch(*fmt++){
			case '%':if(*in++!='%')RET(EINVAL);break;
			case 'Y':if(!digits(&in,4,&f.year))RET(EINVAL);break;
			case 'y':
				if(!digits(&in,2,&value))RET(EINVAL);
				f.year=value>=69?1900+value:2000+value;
				break;
			case 'm':if(!digits(&in,2,&f.month))RET(EINVAL);break;
			case 'd':if(!digits(&in,2,&f.day))RET(EINVAL);break;
			case 'H':if(!digits(&in,2,&f.hour))RET(EINVAL);break;
			case 'M':if(!digits(&in,2,&f.minute))RET(EINVAL);break;
			case 'S':if(!digits(&in,2,&f.second))RET(EINVAL);break;
			default:RET(EINVAL);
		}
	}
	if(*in)RET(EINVAL);
	return build_time(&f,utc,result);
}

int date_parse_time(
	const char*text,const char*format,const timespec*now,bool utc,timespec*result
){
	if(unlikely(!text||!*text||!result))RET(EINVAL);
	if(format)return parse_formatted(text,format,now,utc,result);
	return parse_known(text,now,utc,result);
}

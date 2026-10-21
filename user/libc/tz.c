/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The local time zone, from a POSIX TZ string:
 *   std offset [dst [offset] [,start[/time],end[/time]]]
 * taken from the TZ environment variable, else from the first line of
 * /etc/TZ. Names are three or more letters or <quoted>; an offset is
 * [+-]hh[:mm[:ss]] west of UTC; a rule is Jn (1-365, no leap day), n
 * (0-365) or Mm.w.d. Without TZ, or with one this cannot read (such as a
 * zoneinfo name), the local zone is UTC.
 */

#include<defines.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>

#define TZ_FILE "/etc/TZ"
#define TZ_SOURCE_MAX 128U
#define TZ_NAME_MAX 15U
#define TZ_DEFAULT_TIME (2*3600)

typedef struct tz_rule{
	char kind;
	int month,week,day;
	int32_t time;
}tz_rule;

typedef struct tz_zone{
	char std_name[TZ_NAME_MAX+1];
	char dst_name[TZ_NAME_MAX+1];
	/* Seconds east of UTC. */
	int32_t std_offset,dst_offset;
	bool has_dst;
	tz_rule start,end;
}tz_zone;

static tz_zone tz_current={.std_name="UTC",.dst_name="UTC"};
static char tz_source[TZ_SOURCE_MAX];
static bool tz_loaded;
char*tzname[2]={tz_current.std_name,tz_current.dst_name};

static bool tz_leap(int64_t year){
	return year%4==0&&(year%100!=0||year%400==0);
}

static int64_t tz_days_from_civil(int64_t year,unsigned month,unsigned day){
	int64_t era,yoe,doy,doe;
	year-=month<=2;
	era=(year>=0?year:year-399)/400;
	yoe=year-era*400;
	doy=(153*(month+(month>2?-3:9))+2)/5+day-1;
	doe=yoe*365+yoe/4-yoe/100+doy;
	return era*146097+doe-719468;
}

static const char*tz_parse_name(const char*text,char*name){
	size_t length=0;
	if(*text=='<'){
		for(text++;*text&&*text!='>';text++){
			if(length>=TZ_NAME_MAX)return NULL;
			name[length++]=*text;
		}
		if(*text++!='>')return NULL;
	}else for(;isalpha((unsigned char)*text);text++){
		if(length>=TZ_NAME_MAX)return NULL;
		name[length++]=*text;
	}
	if(length<3)return NULL;
	name[length]=0;
	return text;
}

/* [+-]hh[:mm[:ss]], as seconds; the caller decides which way is east. */
static const char*tz_parse_time(const char*text,int32_t*seconds,unsigned max_hours){
	int sign=1;
	unsigned part[3]={0,0,0};
	if(*text=='+'||*text=='-')sign=*text++=='-'?-1:1;
	for(unsigned index=0;index<3;index++){
		unsigned digits=0;
		if(index&&*text!=':')break;
		if(index)text++;
		while(isdigit((unsigned char)*text)&&digits<3){
			part[index]=part[index]*10+(unsigned)(*text++-'0');
			digits++;
		}
		if(!digits||(index&&part[index]>59)||(!index&&part[index]>max_hours))return NULL;
	}
	*seconds=sign*(int32_t)(part[0]*3600+part[1]*60+part[2]);
	return text;
}

static const char*tz_parse_number(const char*text,int minimum,int maximum,int*value){
	int result=0;
	if(!isdigit((unsigned char)*text))return NULL;
	while(isdigit((unsigned char)*text)){
		result=result*10+(*text++-'0');
		if(result>maximum)return NULL;
	}
	if(result<minimum)return NULL;
	*value=result;
	return text;
}

static const char*tz_parse_rule(const char*text,tz_rule*rule){
	*rule=(tz_rule){.time=TZ_DEFAULT_TIME};
	if(*text=='M'){
		rule->kind='M';
		if(!(text=tz_parse_number(text+1,1,12,&rule->month))||*text++!='.')return NULL;
		if(!(text=tz_parse_number(text,1,5,&rule->week))||*text++!='.')return NULL;
		if(!(text=tz_parse_number(text,0,6,&rule->day)))return NULL;
	}else if(*text=='J'){
		rule->kind='J';
		if(!(text=tz_parse_number(text+1,1,365,&rule->day)))return NULL;
	}else{
		rule->kind='D';
		if(!(text=tz_parse_number(text,0,365,&rule->day)))return NULL;
	}
	if(*text=='/'&&!(text=tz_parse_time(text+1,&rule->time,167)))return NULL;
	return text;
}

static bool tz_parse(const char*text,tz_zone*zone){
	int32_t offset;
	*zone=(tz_zone){0};
	if(!text||!*text||*text==':')return false;
	if(!(text=tz_parse_name(text,zone->std_name)))return false;
	if(!(text=tz_parse_time(text,&offset,24)))return false;
	zone->std_offset=-offset;
	strlcpy(zone->dst_name,zone->std_name,sizeof(zone->dst_name));
	if(!*text)return true;
	if(!(text=tz_parse_name(text,zone->dst_name)))return false;
	zone->has_dst=true;
	zone->dst_offset=zone->std_offset+3600;
	if(*text&&*text!=','){
		if(!(text=tz_parse_time(text,&offset,24)))return false;
		zone->dst_offset=-offset;
	}
	/* Without rules, the ones POSIX leaves to the implementation: US since 2007. */
	if(!*text)text=",M3.2.0,M11.1.0";
	if(*text++!=','||!(text=tz_parse_rule(text,&zone->start)))return false;
	if(*text++!=','||!(text=tz_parse_rule(text,&zone->end)))return false;
	return !*text;
}

static void tz_read_file(char*buffer,size_t size){
	ssize_t length;
	int fd=open(TZ_FILE,O_RDONLY|O_CLOEXEC);
	buffer[0]=0;
	if(fd<0)return;
	do length=read(fd,buffer,size-1);
	while(length<0&&errno==EINTR);
	close(fd);
	if(length<=0)return;
	buffer[length]=0;
	buffer[strcspn(buffer,"\r\n")]=0;
}

/* Running programs follow a change to /etc/TZ, reading it at most once a second. */
void tzset(void){
	static int64_t file_read_at=INT64_MIN;
	char source[TZ_SOURCE_MAX];
	const char*text=getenv("TZ");
	struct timespec now;
	int saved=errno;
	if(text)strlcpy(source,text,sizeof(source));
	else{
		if(clock_gettime(CLOCK_MONOTONIC,&now)<0)now.tv_sec=INT64_MAX;
		if(tz_loaded&&now.tv_sec==file_read_at){
			errno=saved;
			return;
		}
		file_read_at=now.tv_sec;
		tz_read_file(source,sizeof(source));
	}
	if(tz_loaded&&!strcmp(source,tz_source)){
		errno=saved;
		return;
	}
	strlcpy(tz_source,source,sizeof(tz_source));
	if(!tz_parse(source,&tz_current))tz_current=(tz_zone){.std_name="UTC",.dst_name="UTC"};
	tz_loaded=true;
	errno=saved;
}

/* The UTC instant a rule's local wall time falls on, in a year, where offset is in force before it. */
static int64_t tz_transition(const tz_rule*rule,int64_t year,int32_t offset){
	static const unsigned month_days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	int64_t first=tz_days_from_civil(year,1,1),day;
	if(rule->kind=='J')day=rule->day-1+(tz_leap(year)&&rule->day>=60);
	else if(rule->kind=='D')day=rule->day;
	else{
		int64_t month_first=tz_days_from_civil(year,(unsigned)rule->month,1);
		int weekday=(int)((month_first+4)%7+7)%7;
		unsigned length=month_days[rule->month-1]+(rule->month==2&&tz_leap(year));
		int mday=1+(rule->day-weekday+7)%7+(rule->week-1)*7;
		if(mday>(int)length)mday-=7;
		day=month_first-first+mday-1;
	}
	return (first+day)*86400+rule->time-offset;
}

static bool tz_is_dst(const tz_zone*zone,time_t value){
	struct tm utc;
	time_t local=value+zone->std_offset;
	int64_t year,start,end;
	if(!zone->has_dst||!gmtime_r(&local,&utc))return false;
	year=(int64_t)utc.tm_year+1900;
	start=tz_transition(&zone->start,year,zone->std_offset);
	end=tz_transition(&zone->end,year,zone->dst_offset);
	/* South of the equator the summer spans the new year. */
	if(start<end)return value>=start&&value<end;
	return value>=start||value<end;
}

struct tm*localtime_r(const time_t*value,struct tm*result){
	time_t local;
	bool dst;
	if(unlikely(!value||!result)){errno=EINVAL;return NULL;}
	tzset();
	dst=tz_is_dst(&tz_current,*value);
	local=*value+(dst?tz_current.dst_offset:tz_current.std_offset);
	if(!gmtime_r(&local,result))return NULL;
	result->tm_isdst=dst;
	result->tm_gmtoff=dst?tz_current.dst_offset:tz_current.std_offset;
	result->tm_zone=dst?tz_current.dst_name:tz_current.std_name;
	return result;
}

time_t timegm(struct tm*time){
	int64_t year,month,days,seconds;
	time_t result;
	if(unlikely(!time)){errno=EINVAL;return (time_t)-1;}
	month=time->tm_mon;
	year=(int64_t)time->tm_year+1900+month/12;
	month%=12;
	if(month<0){month+=12;year--;}
	days=tz_days_from_civil(year,(unsigned)month+1,1)+time->tm_mday-1;
	seconds=days*86400+(int64_t)time->tm_hour*3600+(int64_t)time->tm_min*60+time->tm_sec;
	result=(time_t)seconds;
	if(!gmtime_r(&result,time))return (time_t)-1;
	return result;
}

/* A wall time a change of offset repeats or skips reads as tm_isdst says, or as standard time. */
time_t mktime(struct tm*time){
	struct tm wall;
	time_t utc,result;
	if(unlikely(!time)){errno=EINVAL;return (time_t)-1;}
	tzset();
	wall=*time;
	if((utc=timegm(&wall))==(time_t)-1&&errno)return (time_t)-1;
	result=utc-tz_current.std_offset;
	if(tz_current.has_dst&&(time->tm_isdst>0||(time->tm_isdst<0&&tz_is_dst(&tz_current,result))))
		result=utc-tz_current.dst_offset;
	if(!localtime_r(&result,time))return (time_t)-1;
	return result;
}

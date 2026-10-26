#include<stdint.h>
#include<time.h>
#include"zipfs-time.h"

/* ZIP DOS times are local wall-clock values. The kernel has no timezone state. */
time_t zipfs_mktime(struct tm*value){
	int64_t year,month,day,era,yoe,doy,days,seconds;
	if(!value)return (time_t)-1;
	year=(int64_t)value->tm_year+1900;
	month=value->tm_mon+1;
	day=value->tm_mday;
	if(month<=2)year--;
	era=(year>=0?year:year-399)/400;
	yoe=year-era*400;
	if(yoe<0||yoe>=400||month<1||month>12||day<1||day>31)return (time_t)-1;
	yoe=yoe-yoe/100+yoe/400;
	doy=(153*(month+(month>2?-3:9))+2)/5+day-1;
	days=era*146097+yoe*365+yoe/4-yoe/100+doy;
	seconds=(days-719468)*86400+
		(int64_t)value->tm_hour*3600+
		(int64_t)value->tm_min*60+value->tm_sec;
	return (time_t)seconds;
}

struct tm*zipfs_localtime_r(const time_t*value,struct tm*result){
	static const uint16_t month_days[]={0,31,59,90,120,151,181,212,243,273,304,334};
	int64_t seconds,days,era,doe,yoe,month,day,year,z;
	if(!value||!result)return NULL;
	seconds=*value;
	days=seconds/86400;
	z=days+719468;
	era=(z>=0?z:z-146096)/146097;
	doe=z-era*146097;
	yoe=(doe-doe/1460+doe/36524-doe/146096)/365;
	year=yoe+era*400;
	doe-=365*yoe+yoe/4-yoe/100;
	month=(5*doe+2)/153;
	day=doe-(153*month+2)/5+1;
	year+=month>=10;
	month+=month<10?3:-9;
	seconds%=86400;
	if(seconds<0)seconds+=86400;
	result->tm_sec=(int)(seconds%60);
	result->tm_min=(int)(seconds/60%60);
	result->tm_hour=(int)(seconds/3600);
	result->tm_mday=(int)day;
	result->tm_mon=(int)month-1;
	result->tm_year=(int)year-1900;
	result->tm_wday=(int)((days+4)%7);
	if(result->tm_wday<0)result->tm_wday+=7;
	result->tm_yday=(int)month_days[month-1]+(int)day-1;
	if(month>2&&year%4==0&&(year%100!=0||year%400==0))result->tm_yday++;
	result->tm_isdst=0;
	result->tm_gmtoff=0;
	result->tm_zone="UTC";
	return result;
}

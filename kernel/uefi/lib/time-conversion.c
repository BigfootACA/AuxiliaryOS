/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"time-conversion.h"

static bool time_context_valid(int16_t timezone,uint8_t daylight){
	return (timezone==EFI_UNSPECIFIED_TIMEZONE||(timezone>=-1440&&timezone<=1440))&&
		!(daylight&~(EFI_TIME_ADJUST_DAYLIGHT|EFI_TIME_IN_DAYLIGHT));
}

static void civil_from_days(int64_t days,uint16_t*year,uint8_t*month,uint8_t*day){
	days+=719468;
	int64_t era=(days>=0?days:days-146096)/146097;
	uint64_t doe=(uint64_t)(days-era*146097);
	uint64_t yoe=(doe-doe/1460+doe/36524-doe/146096)/365;
	int64_t y=(int64_t)yoe+era*400;
	uint64_t doy=doe-(365*yoe+yoe/4-yoe/100);
	uint64_t mp=(5*doy+2)/153;
	uint64_t d=doy-(153*mp+2)/5+1;
	int64_t m=(int64_t)mp+(mp<10?3:-9);
	y+=(m<=2);
	*year=(uint16_t)y,*month=(uint8_t)m,*day=(uint8_t)d;
}

static int64_t days_from_civil(uint16_t year,uint8_t month,uint8_t day){
	int64_t y=year;
	y-=month<=2;
	int64_t era=(y>=0?y:y-399)/400;
	uint64_t yoe=(uint64_t)(y-era*400);
	uint64_t doy=(153*((int64_t)month+(month>2?-3:9))+2)/5+day-1;
	uint64_t doe=yoe*365+yoe/4-yoe/100+doy;
	return era*146097+(int64_t)doe-719468;
}

bool efi_time_to_timespec(const efi_time*value,timespec*result){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(
		!value||!result||value->year<1900||value->year>9999||value->month<1||value->month>12||
		value->day<1||value->day>31||value->hour>23||value->minute>59||value->second>59||
		value->nanosecond>=1000000000||!time_context_valid(value->timezone,value->daylight)
	)return false;
	bool leap=!(value->year%4)&&(value->year%100||!(value->year%400));
	if(value->day>(value->month==2?days[1]+leap:days[value->month-1]))return false;
	int64_t seconds=days_from_civil(value->year,value->month,value->day)*86400+
		value->hour*3600+value->minute*60+value->second;
	/* UEFI 2.11: Localtime = UTC - TimeZone. Daylight is metadata. */
	if(value->timezone!=EFI_UNSPECIFIED_TIMEZONE)seconds+=(int64_t)value->timezone*60;
	*result=(timespec){.tv_sec=seconds,.tv_nsec=value->nanosecond};
	return true;
}

bool efi_time_from_timespec(const timespec*time,int16_t timezone,uint8_t daylight,efi_time*result){
	if(!time||!result||!time_context_valid(timezone,daylight)||time->tv_nsec<0||time->tv_nsec>=1000000000)return false;
	/* Bound UTC first, including the maximum timezone displacement. */
	if(time->tv_sec<INT64_C(-2209075200)||time->tv_sec>INT64_C(253402387199))return false;
	int64_t local=time->tv_sec;
	if(timezone!=EFI_UNSPECIFIED_TIMEZONE)local-=(int64_t)timezone*60;
	if(local<INT64_C(-2208988800)||local>INT64_C(253402300799))return false;
	int64_t days=local/86400,seconds=local%86400;
	if(seconds<0){
		days--;
		seconds+=86400;
	}
	efi_time value={0};
	civil_from_days(days,&value.year,&value.month,&value.day);
	value.hour=seconds/3600;
	value.minute=(seconds%3600)/60;
	value.second=seconds%60;
	value.nanosecond=time->tv_nsec;
	value.timezone=timezone;
	value.daylight=daylight;
	*result=value;
	return true;
}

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
#include<sys/time.h>
#include<sys/timex.h>
#include<sys/resource.h>
#include<syscall.h>

#if __SIZEOF_POINTER__==4
#define SYS_clock_gettime 403
#define SYS_clock_settime 404
#define SYS_clock_adjtime 405
#define SYS_clock_getres 406
#if defined(__arm__)
#define SYS_gettimeofday_legacy 78
#define SYS_settimeofday_legacy 79
#else
#define SYS_gettimeofday_legacy 169
#define SYS_settimeofday_legacy 170
#endif
#elif defined(__x86_64__)
#define SYS_clock_gettime 228
#define SYS_clock_settime 227
#define SYS_clock_adjtime 305
#define SYS_clock_getres 229
#define SYS_gettimeofday 96
#define SYS_settimeofday 164
#define SYS_adjtimex 159
#else
#define SYS_clock_gettime 113
#define SYS_clock_settime 112
#define SYS_clock_adjtime 266
#define SYS_clock_getres 114
#define SYS_gettimeofday 169
#define SYS_settimeofday 170
#define SYS_adjtimex 171
#endif

typedef struct libc_kernel_timex64{
	uint32_t modes;
	int32_t pad_modes;
	int64_t offset;
	int64_t freq;
	int64_t maxerror;
	int64_t esterror;
	int32_t status;
	int32_t pad_status;
	int64_t constant;
	int64_t precision;
	int64_t tolerance;
	int64_t time_sec;
	int64_t time_usec;
	int64_t tick;
	int64_t ppsfreq;
	int64_t jitter;
	int32_t shift;
	int32_t pad_shift;
	int64_t stabil;
	int64_t jitcnt;
	int64_t calcnt;
	int64_t errcnt;
	int64_t stbcnt;
	int32_t tai;
	int32_t padding[11];
}libc_kernel_timex64;

static_assert(sizeof(libc_kernel_timex64)==208,"Linux time64 timex ABI mismatch");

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

int clock_settime(clockid_t id,const struct timespec*ts){
	intn_t r=syscall(SYS_clock_settime,(uintn_t)(intn_t)id,(uintn_t)ts);
	if(r<0){errno=(int)-r;return -1;}
	errno=0;
	return 0;
}

int clock_getres(clockid_t id,struct timespec*resolution){
	intn_t r=syscall(SYS_clock_getres,(uintn_t)(intn_t)id,(uintn_t)resolution);
	if(r<0){errno=(int)-r;return -1;}
	errno=0;
	return 0;
}

int gettimeofday(struct timeval*restrict result,void*restrict timezone){
	#if __SIZEOF_POINTER__==8
	intn_t r=syscall(SYS_gettimeofday,(uintn_t)result,(uintn_t)timezone);
	if(r<0){errno=(int)-r;return -1;}
	errno=0;
	return 0;
	#else
	struct timespec now;
	intn_t r;
	if(result){
		if(clock_gettime(CLOCK_REALTIME,&now)<0)return -1;
		result->tv_sec=now.tv_sec;
		result->tv_usec=now.tv_nsec/1000;
	}
	if(timezone){
		r=syscall(SYS_gettimeofday_legacy,0,(uintn_t)timezone);
		if(r<0){errno=(int)-r;return -1;}
	}
	errno=0;
	return 0;
	#endif
}

int settimeofday(const struct timeval*value,const struct timezone*timezone){
	#if __SIZEOF_POINTER__==8
	intn_t r=syscall(SYS_settimeofday,(uintn_t)value,(uintn_t)timezone);
	if(r<0){errno=(int)-r;return -1;}
	errno=0;
	return 0;
	#else
	struct timespec time;
	intn_t r;
	if(!value&&!timezone){
		r=syscall(SYS_settimeofday_legacy,0,0,0,0,0,0);
		if(r<0){errno=(int)-r;return -1;}
		errno=0;return 0;
	}
	if(value){
		if(value->tv_usec<0||value->tv_usec>=1000000){errno=EINVAL;return -1;}
		time.tv_sec=value->tv_sec;
		time.tv_nsec=value->tv_usec*1000;
		if(clock_settime(CLOCK_REALTIME,&time)<0)return -1;
	}
	if(timezone){
		r=syscall(SYS_settimeofday_legacy,0,(uintn_t)timezone);
		if(r<0){errno=(int)-r;return -1;}
	}
	errno=0;
	return 0;
	#endif
}

static void timex_to_wire(libc_kernel_timex64*wire,const struct timex*value){
	memzero(wire,sizeof(*wire));
	wire->modes=value->modes;
	wire->offset=value->offset;
	wire->freq=value->freq;
	wire->maxerror=value->maxerror;
	wire->esterror=value->esterror;
	wire->status=value->status;
	wire->constant=value->constant;
	wire->precision=value->precision;
	wire->tolerance=value->tolerance;
	wire->time_sec=value->time.tv_sec;
	wire->time_usec=value->time.tv_usec;
	wire->tick=value->tick;
	wire->ppsfreq=value->ppsfreq;
	wire->jitter=value->jitter;
	wire->shift=value->shift;
	wire->stabil=value->stabil;
	wire->jitcnt=value->jitcnt;
	wire->calcnt=value->calcnt;
	wire->errcnt=value->errcnt;
	wire->stbcnt=value->stbcnt;
	wire->tai=value->tai;
}

static bool timex_value_fits_long(int64_t value){
	return value>=(int64_t)LONG_MIN&&value<=(int64_t)LONG_MAX;
}

static int timex_from_wire(struct timex*value,const libc_kernel_timex64*wire){
	if(!timex_value_fits_long(wire->offset)||
	   !timex_value_fits_long(wire->freq)||
	   !timex_value_fits_long(wire->maxerror)||
	   !timex_value_fits_long(wire->esterror)||
	   !timex_value_fits_long(wire->constant)||
	   !timex_value_fits_long(wire->precision)||
	   !timex_value_fits_long(wire->tolerance)||
	   !timex_value_fits_long(wire->tick)||
	   !timex_value_fits_long(wire->ppsfreq)||
	   !timex_value_fits_long(wire->jitter)||
	   !timex_value_fits_long(wire->stabil)||
	   !timex_value_fits_long(wire->jitcnt)||
	   !timex_value_fits_long(wire->calcnt)||
	   !timex_value_fits_long(wire->errcnt)||
	   !timex_value_fits_long(wire->stbcnt)){
		errno=EOVERFLOW;
		return -1;
	}
	value->modes=wire->modes;
	value->offset=(long)wire->offset;
	value->freq=(long)wire->freq;
	value->maxerror=(long)wire->maxerror;
	value->esterror=(long)wire->esterror;
	value->status=wire->status;
	value->constant=(long)wire->constant;
	value->precision=(long)wire->precision;
	value->tolerance=(long)wire->tolerance;
	value->time.tv_sec=wire->time_sec;
	value->time.tv_usec=wire->time_usec;
	value->tick=(long)wire->tick;
	value->ppsfreq=(long)wire->ppsfreq;
	value->jitter=(long)wire->jitter;
	value->shift=wire->shift;
	value->stabil=(long)wire->stabil;
	value->jitcnt=(long)wire->jitcnt;
	value->calcnt=(long)wire->calcnt;
	value->errcnt=(long)wire->errcnt;
	value->stbcnt=(long)wire->stbcnt;
	value->tai=wire->tai;
	memcpy(value->__padding,wire->padding,sizeof(value->__padding));
	return 0;
}

int clock_adjtime(clockid_t id,struct timex*value){
	libc_kernel_timex64 wire;
	intn_t r;
	if(!value){errno=EFAULT;return -1;}
	timex_to_wire(&wire,value);
	r=syscall(SYS_clock_adjtime,(uintn_t)(intn_t)id,(uintn_t)&wire);
	if(r<0){errno=(int)-r;return -1;}
	if(timex_from_wire(value,&wire)<0)return -1;
	errno=0;
	return (int)r;
}

int adjtimex(struct timex*value){
	#if __SIZEOF_POINTER__==4
	return clock_adjtime(CLOCK_REALTIME,value);
	#else
	libc_kernel_timex64 wire;
	intn_t r;
	if(!value){errno=EFAULT;return -1;}
	timex_to_wire(&wire,value);
	r=syscall(SYS_adjtimex,(uintn_t)&wire);
	if(r<0){errno=(int)-r;return -1;}
	if(timex_from_wire(value,&wire)<0)return -1;
	errno=0;
	return (int)r;
	#endif
}

int ntp_adjtime(struct timex*value){return adjtimex(value);}

int ntp_gettime(struct ntptimeval*value){
	struct timex query={0};
	int state;
	if(!value){errno=EFAULT;return -1;}
	state=adjtimex(&query);
	if(state<0)return -1;
	value->time=query.time;
	value->maxerror=query.maxerror;
	value->esterror=query.esterror;
	value->tai=query.tai;
	return state;
}

int adjtime(const struct timeval*delta,struct timeval*old_delta){
	struct timex request={0};
	if(delta){
		if(delta->tv_usec<=-1000000||delta->tv_usec>=1000000){
			errno=EINVAL;
			return -1;
		}
		long offset;
		if(delta->tv_sec>LONG_MAX/1000000L||
		   delta->tv_sec<LONG_MIN/1000000L){errno=EINVAL;return -1;}
		offset=(long)delta->tv_sec*1000000L;
		if((delta->tv_usec>0&&offset>LONG_MAX-delta->tv_usec)||
		   (delta->tv_usec<0&&offset<LONG_MIN-delta->tv_usec)){
			errno=EINVAL;return -1;
		}
		offset+=(long)delta->tv_usec;
		request.modes=ADJ_OFFSET_SINGLESHOT;
		request.offset=offset;
	}else request.modes=ADJ_OFFSET_SS_READ;
	if(adjtimex(&request)<0)return -1;
	if(old_delta){
		/* ADJ_OFFSET_SINGLESHOT and SS_READ always return microseconds. */
		old_delta->tv_sec=request.offset/1000000L;
		old_delta->tv_usec=request.offset%1000000L;
		if(old_delta->tv_usec<0){
			old_delta->tv_sec--;
			old_delta->tv_usec+=1000000;
		}
	}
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

clock_t clock(void){
	struct rusage usage;
	int64_t seconds,microseconds;
	if(getrusage(RUSAGE_SELF,&usage)<0)return (clock_t)-1;
	seconds=(int64_t)usage.ru_utime.tv_sec+(int64_t)usage.ru_stime.tv_sec;
	microseconds=(int64_t)usage.ru_utime.tv_usec+
		(int64_t)usage.ru_stime.tv_usec;
	return (clock_t)(seconds*(int64_t)CLOCKS_PER_SEC+microseconds);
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
	result->tm_zone="UTC";
	errno=0;
	return result;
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

typedef struct strftime_output{
	char*buffer;
	size_t capacity;
	size_t length;
	bool overflow;
}strftime_output;

static void strftime_write_char(strftime_output*output,char value){
	if(output->capacity&&output->length+1<output->capacity)
		output->buffer[output->length]=value;
	else output->overflow=true;
	output->length++;
}

static void strftime_write_string(strftime_output*output,const char*value){
	while(*value)strftime_write_char(output,*value++);
}

static void strftime_write_number(
	strftime_output*output,int64_t value,unsigned width,char padding
){
	char digits[32];
	unsigned count=0;
	uint64_t magnitude;
	bool negative=value<0;
	if(negative)magnitude=(uint64_t)(-(value+1))+1;
	else magnitude=(uint64_t)value;
	do{
		digits[count++]=(char)('0'+magnitude%10);
		magnitude/=10;
	}while(magnitude&&count<sizeof(digits));
	if(negative&&padding=='0'){
		strftime_write_char(output,'-');
		negative=false;
		if(width)width--;
	}
	while(width>count+(negative?1U:0U)){
		strftime_write_char(output,padding);
		width--;
	}
	if(negative)strftime_write_char(output,'-');
	while(count)strftime_write_char(output,digits[--count]);
}

static int64_t strftime_year(const struct tm*time){
	return (int64_t)time->tm_year+1900;
}

static unsigned strftime_days_in_year(int64_t year){
	return leap_year(year)?366U:365U;
}

static void strftime_iso_week(
	const struct tm*time,int64_t*week_year,unsigned*week
){
	int monday=(time->tm_wday+6)%7;
	int thursday=time->tm_yday+3-monday;
	int64_t year=strftime_year(time);
	if(thursday<0){
		year--;
		thursday+=(int)strftime_days_in_year(year);
	}else if(thursday>=(int)strftime_days_in_year(year)){
		thursday-=(int)strftime_days_in_year(year);
		year++;
	}
	*week_year=year;
	*week=(unsigned)(thursday/7+1);
}

static int64_t strftime_days_from_civil(int64_t year,unsigned month,unsigned day){
	int64_t era,year_of_era,day_of_era;
	unsigned day_of_year,month_prime;
	year-=month<=2;
	era=(year>=0?year:year-399)/400;
	year_of_era=year-era*400;
	month_prime=month>2?month-3:month+9;
	day_of_year=(153*month_prime+2)/5+day-1;
	day_of_era=year_of_era*365+year_of_era/4-year_of_era/100+day_of_year;
	return era*146097+day_of_era-719468;
}

static int64_t strftime_epoch_seconds(const struct tm*time){
	int64_t days=strftime_days_from_civil(
		strftime_year(time),(unsigned)time->tm_mon+1,(unsigned)time->tm_mday
	);
	return days*86400+(int64_t)time->tm_hour*3600+
		(int64_t)time->tm_min*60+time->tm_sec-time->tm_gmtoff;
}

static void strftime_format(
	strftime_output*output,const char*format,const struct tm*time
){
	static const char*const short_weekdays[]={
		"Sun","Mon","Tue","Wed","Thu","Fri","Sat"
	};
	static const char*const long_weekdays[]={
		"Sunday","Monday","Tuesday","Wednesday","Thursday","Friday","Saturday"
	};
	static const char*const short_months[]={
		"Jan","Feb","Mar","Apr","May","Jun",
		"Jul","Aug","Sep","Oct","Nov","Dec"
	};
	static const char*const long_months[]={
		"January","February","March","April","May","June",
		"July","August","September","October","November","December"
	};
	while(*format){
		char specifier,padding='0';
		unsigned width=0;
		bool no_padding=false;
		int64_t year,iso_year;
		unsigned iso_week;
		if(*format!='%'){
			strftime_write_char(output,*format++);
			continue;
		}
		format++;
		if(*format=='-'||*format=='_'||*format=='0'){
			no_padding=*format=='-';
			if(*format=='_')padding=' ';
			format++;
		}
		while(*format>='0'&&*format<='9'){
			width=width*10+(unsigned)(*format-'0');
			format++;
		}
		if(*format=='E'||*format=='O')format++;
		specifier=*format;
		if(!specifier)break;
		format++;
		year=strftime_year(time);
		switch(specifier){
			case '%':strftime_write_char(output,'%');break;
			case 'a':
				if(time->tm_wday>=0&&time->tm_wday<7)
					strftime_write_string(output,short_weekdays[time->tm_wday]);
				break;
			case 'A':
				if(time->tm_wday>=0&&time->tm_wday<7)
					strftime_write_string(output,long_weekdays[time->tm_wday]);
				break;
			case 'b':case 'h':
				if(time->tm_mon>=0&&time->tm_mon<12)
					strftime_write_string(output,short_months[time->tm_mon]);
				break;
			case 'B':
				if(time->tm_mon>=0&&time->tm_mon<12)
					strftime_write_string(output,long_months[time->tm_mon]);
				break;
			case 'c':strftime_format(output,"%a %b %e %H:%M:%S %Y",time);break;
			case 'C':strftime_write_number(output,year/100,no_padding?0:width?:2,padding);break;
			case 'd':strftime_write_number(output,time->tm_mday,no_padding?0:width?:2,padding);break;
			case 'D':strftime_format(output,"%m/%d/%y",time);break;
			case 'e':strftime_write_number(output,time->tm_mday,no_padding?0:width?:2,' ');break;
			case 'F':strftime_format(output,"%Y-%m-%d",time);break;
			case 'g':
				strftime_iso_week(time,&iso_year,&iso_week);
				strftime_write_number(output,(iso_year%100+100)%100,no_padding?0:width?:2,padding);
				break;
			case 'G':
				strftime_iso_week(time,&iso_year,&iso_week);
				strftime_write_number(output,iso_year,no_padding?0:width?:4,padding);
				break;
			case 'H':strftime_write_number(output,time->tm_hour,no_padding?0:width?:2,padding);break;
			case 'I':
				strftime_write_number(output,(time->tm_hour%12)?:12,no_padding?0:width?:2,padding);
				break;
			case 'j':strftime_write_number(output,time->tm_yday+1,no_padding?0:width?:3,padding);break;
			case 'k':strftime_write_number(output,time->tm_hour,no_padding?0:width?:2,' ');break;
			case 'l':
				strftime_write_number(output,(time->tm_hour%12)?:12,no_padding?0:width?:2,' ');
				break;
			case 'm':strftime_write_number(output,time->tm_mon+1,no_padding?0:width?:2,padding);break;
			case 'M':strftime_write_number(output,time->tm_min,no_padding?0:width?:2,padding);break;
			case 'n':strftime_write_char(output,'\n');break;
			case 'p':strftime_write_string(output,time->tm_hour<12?"AM":"PM");break;
			case 'P':strftime_write_string(output,time->tm_hour<12?"am":"pm");break;
			case 'r':strftime_format(output,"%I:%M:%S %p",time);break;
			case 'R':strftime_format(output,"%H:%M",time);break;
			case 's':strftime_write_number(output,strftime_epoch_seconds(time),width,'0');break;
			case 'S':strftime_write_number(output,time->tm_sec,no_padding?0:width?:2,padding);break;
			case 't':strftime_write_char(output,'\t');break;
			case 'T':strftime_format(output,"%H:%M:%S",time);break;
			case 'u':strftime_write_number(output,time->tm_wday?:7,no_padding?0:width?:1,padding);break;
			case 'U':
				strftime_write_number(output,(time->tm_yday+7-time->tm_wday)/7,no_padding?0:width?:2,padding);
				break;
			case 'V':
				strftime_iso_week(time,&iso_year,&iso_week);
				strftime_write_number(output,iso_week,no_padding?0:width?:2,padding);
				break;
			case 'w':strftime_write_number(output,time->tm_wday,no_padding?0:width?:1,padding);break;
			case 'W':
				strftime_write_number(output,(time->tm_yday+7-(time->tm_wday+6)%7)/7,no_padding?0:width?:2,padding);
				break;
			case 'x':strftime_format(output,"%m/%d/%y",time);break;
			case 'X':strftime_format(output,"%H:%M:%S",time);break;
			case 'y':strftime_write_number(output,(year%100+100)%100,no_padding?0:width?:2,padding);break;
			case 'Y':strftime_write_number(output,year,no_padding?0:width?:4,padding);break;
			case 'z':{
				long offset=time->tm_gmtoff<0?-time->tm_gmtoff:time->tm_gmtoff;
				strftime_write_char(output,time->tm_gmtoff<0?'-':'+');
				strftime_write_number(output,offset/3600*100+offset%3600/60,4,'0');
				break;
			}
			case 'Z':strftime_write_string(output,time->tm_zone?:"UTC");break;
			case '+':strftime_format(output,"%a %b %e %H:%M:%S %Z %Y",time);break;
			default:
				strftime_write_char(output,'%');
				strftime_write_char(output,specifier);
				break;
		}
	}
}

size_t strftime(
	char*restrict buffer,size_t length,const char*restrict format,
	const struct tm*restrict time
){
	strftime_output output={
		.buffer=buffer,
		.capacity=length,
	};
	if(!buffer||!format||!time||!length)return 0;
	strftime_format(&output,format,time);
	if(output.length<length)buffer[output.length]=0;
	else buffer[length-1]=0;
	return output.overflow?0:output.length;
}

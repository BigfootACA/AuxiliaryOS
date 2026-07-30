/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<time.h>
#include"date_util.h"

typedef struct output{
	char*buffer;
	size_t size;
	size_t used;
	bool failed;
}output;

static void append(output*out,const char*text){
	size_t len=strlen(text);
	if(out->failed)return;
	if(len>=out->size-out->used){out->failed=true;return;}
	memcpy(out->buffer+out->used,text,len);
	out->used+=len;
	out->buffer[out->used]=0;
}

static void append_char(output*out,char value){
	char text[2]={value,0};
	append(out,text);
}

static void append_number(output*out,long long value,int width,char pad){
	char text[48],format[16];
	if(width<=0)strlcpy(format,"%lld",sizeof(format));
	else if(pad=='0')snprintf(format,sizeof(format),"%%0%d%s",width,"lld");
	else snprintf(format,sizeof(format),"%%%d%s",width,"lld");
	snprintf(text,sizeof(text),format,value);
	append(out,text);
}

static void append_nsec(output*out,int64_t nsec,int width){
	char value[10];
	int i;
	if(width<0)width=9;
	if(width==0)return;
	snprintf(value,sizeof(value),"%09lld",nsec);
	for(i=0;i<width&&!out->failed;i++)
		append_char(out,i<9?value[i]:'0');
}

static bool iso_long_year(int year,int jan1){
	int iso_jan1=jan1==0?7:jan1;
	return iso_jan1==4||(iso_jan1==3&&
		(year%4==0&&(year%100!=0||year%400==0)));
}

static void iso_week(const struct tm*time,int*year,int*week){
	int current=time->tm_year+1900;
	int iso_day=time->tm_wday?time->tm_wday:7;
	int value=(time->tm_yday+10-iso_day)/7;
	int jan1=(time->tm_wday-time->tm_yday%7+7)%7;
	if(value<1){
		int previous=current-1;
		int prev_jan1=(jan1-(365+
			(previous%4==0&&(previous%100!=0||previous%400==0)))%7+7)%7;
		*year=previous;
		*week=iso_long_year(previous,prev_jan1)?53:52;
	}else if(value==53&&!iso_long_year(current,jan1)){
		*year=current+1;
		*week=1;
	}else{
		*year=current;
		*week=value;
	}
}

static void format_into(
	output*out,const char*format,const struct tm*time,const timespec*stamp
){
	static const char*const short_days[]={"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
	static const char*const long_days[]={"Sunday","Monday","Tuesday","Wednesday","Thursday","Friday","Saturday"};
	static const char*const short_months[]={"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
	static const char*const long_months[]={"January","February","March","April","May","June","July","August","September","October","November","December"};
	while(*format&&!out->failed){
		char pad='0',code;
		int width=-1,colons=0,iso_year,iso_number;
		if(*format!='%'){append_char(out,*format++);continue;}
		format++;
		if(*format=='-'){width=0;format++;}
		else if(*format=='_'){pad=' ';format++;}
		else if(*format=='0'){format++;}
		while(isdigit((unsigned char)*format)){
			if(width<0)width=0;
			width=width*10+*format++-'0';
		}
		while(*format==':'){colons++;format++;}
		if(*format=='E'||*format=='O')format++;
		if(!(code=*format++)){out->failed=true;break;}
		switch(code){
			case '%':append_char(out,'%');break;
			case 'a':append(out,short_days[time->tm_wday]);break;
			case 'A':append(out,long_days[time->tm_wday]);break;
			case 'b':case 'h':append(out,short_months[time->tm_mon]);break;
			case 'B':append(out,long_months[time->tm_mon]);break;
			case 'c':format_into(out,"%a %b %e %H:%M:%S %Y",time,stamp);break;
			case 'C':append_number(out,(time->tm_year+1900)/100,width<0?2:width,pad);break;
			case 'd':append_number(out,time->tm_mday,width<0?2:width,pad);break;
			case 'D':format_into(out,"%m/%d/%y",time,stamp);break;
			case 'e':append_number(out,time->tm_mday,width<0?2:width,width<0?' ':pad);break;
			case 'F':format_into(out,"%Y-%m-%d",time,stamp);break;
			case 'g':iso_week(time,&iso_year,&iso_number);append_number(out,iso_year%100,width<0?2:width,pad);break;
			case 'G':iso_week(time,&iso_year,&iso_number);append_number(out,iso_year,width<0?4:width,pad);break;
			case 'H':append_number(out,time->tm_hour,width<0?2:width,pad);break;
			case 'I':append_number(out,time->tm_hour%12?:12,width<0?2:width,pad);break;
			case 'j':append_number(out,time->tm_yday+1,width<0?3:width,pad);break;
			case 'k':append_number(out,time->tm_hour,width<0?2:width,width<0?' ':pad);break;
			case 'l':append_number(out,time->tm_hour%12?:12,width<0?2:width,width<0?' ':pad);break;
			case 'm':append_number(out,time->tm_mon+1,width<0?2:width,pad);break;
			case 'M':append_number(out,time->tm_min,width<0?2:width,pad);break;
			case 'n':append_char(out,'\n');break;
			case 'N':append_nsec(out,stamp->tv_nsec,width);break;
			case 'p':append(out,time->tm_hour<12?"AM":"PM");break;
			case 'P':append(out,time->tm_hour<12?"am":"pm");break;
			case 'q':append_number(out,time->tm_mon/3+1,width<0?1:width,pad);break;
			case 'r':format_into(out,"%I:%M:%S %p",time,stamp);break;
			case 'R':format_into(out,"%H:%M",time,stamp);break;
			case 's':append_number(out,stamp->tv_sec,width<0?0:width,pad);break;
			case 'S':append_number(out,time->tm_sec,width<0?2:width,pad);break;
			case 't':append_char(out,'\t');break;
			case 'T':format_into(out,"%H:%M:%S",time,stamp);break;
			case 'u':append_number(out,time->tm_wday?:7,width<0?1:width,pad);break;
			case 'U':append_number(out,(time->tm_yday+7-time->tm_wday)/7,width<0?2:width,pad);break;
			case 'V':iso_week(time,&iso_year,&iso_number);append_number(out,iso_number,width<0?2:width,pad);break;
			case 'w':append_number(out,time->tm_wday,width<0?1:width,pad);break;
			case 'W':append_number(out,(time->tm_yday+7-(time->tm_wday?time->tm_wday-1:6))/7,width<0?2:width,pad);break;
			case 'x':format_into(out,"%m/%d/%y",time,stamp);break;
			case 'X':format_into(out,"%H:%M:%S",time,stamp);break;
			case 'y':append_number(out,(time->tm_year+1900)%100,width<0?2:width,pad);break;
			case 'Y':append_number(out,time->tm_year+1900,width<0?4:width,pad);break;
			case 'z':
				append(out,colons==0?"+0000":colons==1?"+00:00":
					colons==2?"+00:00:00":"+00");
				break;
			case 'Z':append(out,"UTC");break;
			default:out->failed=true;break;
		}
	}
}

int date_format_time(
	char*out,size_t size,const char*format,const timespec*stamp,bool utc
){
	struct tm time;
	output result={.buffer=out,.size=size};
	if(unlikely(!out||size==0||!format||!stamp))RET(EINVAL);
	out[0]=0;
	if(!(utc?gmtime_r(&stamp->tv_sec,&time):
	   localtime_r(&stamp->tv_sec,&time)))return errno?:EOVERFLOW;
	format_into(&result,format,&time,stamp);
	if(result.failed)RET(EOVERFLOW);
	RET(0);
}

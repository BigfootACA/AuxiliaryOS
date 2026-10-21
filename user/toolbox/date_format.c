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
	int error;
}output;

static void append(output*out,const char*text){
	size_t len=strlen(text);
	if(out->error)return;
	if(len>=out->size-out->used){out->error=EOVERFLOW;return;}
	memcpy(out->buffer+out->used,text,len);
	out->used+=len;
	out->buffer[out->used]=0;
}

static void append_char(output*out,char value){
	char text[2]={value,0};
	append(out,text);
}

static void append_number_sign(
	output*out,long long value,int width,char pad,bool positive_sign
){
	char text[48];
	const char*digits=text;
	size_t length,padding;
	bool negative=value<0;
	if(snprintf(text,sizeof(text),"%lld",value)<0){out->error=EINVAL;return;}
	if(negative)digits++;
	length=strlen(digits)+(negative||positive_sign);
	padding=width>0&&(size_t)width>length?(size_t)width-length:0;
	if(pad!='0')while(padding--)append_char(out,pad);
	if(negative)append_char(out,'-');
	else if(positive_sign)append_char(out,'+');
	if(pad=='0')while(padding--)append_char(out,'0');
	append(out,digits);
}

static void append_number(output*out,long long value,int width,char pad){
	append_number_sign(out,value,width,pad,false);
}

static void append_year(
	output*out,long long value,int width,char pad,bool plus,int normal_width
){
	char digits[48];
	size_t length;
	bool sign=false;
	if(snprintf(digits,sizeof(digits),"%lld",value)<0){out->error=EINVAL;return;}
	length=strlen(digits)-(digits[0]=='-');
	if(plus&&value>=0&&(length>(size_t)normal_width||width>normal_width))sign=true;
	append_number_sign(out,value,width<0?normal_width:width,pad,sign);
}

static void append_nsec(output*out,int64_t nsec,int width){
	char value[10];
	int i;
	if(width<0)width=9;
	if(width==0)return;
	snprintf(value,sizeof(value),"%09lld",nsec);
	for(i=0;i<width&&!out->error;i++)
		append_char(out,i<9?value[i]:'0');
}

static void append_case(output*out,const char*text,bool upper,bool swap){
	for(;*text&&!out->error;text++){
		unsigned char ch=(unsigned char)*text;
		if(upper)ch=(unsigned char)toupper(ch);
		else if(swap)ch=(unsigned char)(islower(ch)?toupper(ch):
			isupper(ch)?tolower(ch):ch);
		append_char(out,(char)ch);
	}
}

static void append_text(
	output*out,const char*text,bool upper,bool swap,int width,char pad,bool no_pad
){
	size_t length=strlen(text),padding=
		!no_pad&&width>0&&(size_t)width>length?(size_t)width-length:0;
	while(padding--)append_char(out,pad);
	append_case(out,text,upper,swap);
}

static int field_width(bool no_pad,int requested,int normal){
	return no_pad?0:requested<0?normal:requested;
}

static void format_into(
	output*out,const char*format,const struct tm*time,const timespec*stamp
);

static void append_composite(
	output*out,const char*format,const struct tm*time,const timespec*stamp,
	bool upper,bool swap,int width,char pad,bool no_pad
){
	char buffer[128];
	output nested={.buffer=buffer,.size=sizeof(buffer)};
	buffer[0]=0;
	format_into(&nested,format,time,stamp);
	if(nested.error){out->error=nested.error;return;}
	append_text(out,buffer,upper,swap,width,pad,no_pad);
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
	while(*format&&!out->error){
		char pad='0',code;
		int width=-1,colons=0,iso_year,iso_number;
		bool plus=false,upper=false,swap=false,no_pad=false,pad_set=false,flags=true;
		if(*format!='%'){append_char(out,*format++);continue;}
		format++;
		while(flags)switch(*format){
			case '-':no_pad=true;format++;break;
			case '_':pad=' ';pad_set=true;format++;break;
			case '0':pad='0';pad_set=true;format++;break;
			case '+':plus=true;pad='0';pad_set=true;format++;break;
			case '^':upper=true;format++;break;
			case '#':swap=true;format++;break;
			default:flags=false;break;
		}
		while(isdigit((unsigned char)*format)){
			if(width<0)width=0;
			if(width>1000000/10){out->error=EOVERFLOW;break;}
			width=width*10+*format++-'0';
		}
		if(out->error)break;
		while(*format==':'){colons++;format++;}
		if(*format=='E'||*format=='O')format++;
		if(!(code=*format++)){out->error=EINVAL;break;}
		switch(code){
			case '%':append_char(out,'%');break;
			case 'a':append_text(out,short_days[time->tm_wday],upper,swap,width,pad_set?pad:' ',no_pad);break;
			case 'A':append_text(out,long_days[time->tm_wday],upper,swap,width,pad_set?pad:' ',no_pad);break;
			case 'b':case 'h':append_text(out,short_months[time->tm_mon],upper,swap,width,pad_set?pad:' ',no_pad);break;
			case 'B':append_text(out,long_months[time->tm_mon],upper,swap,width,pad_set?pad:' ',no_pad);break;
			case 'c':append_composite(out,"%a %b %e %H:%M:%S %Y",time,stamp,upper,swap,width,pad_set?pad:' ',no_pad);break;
			case 'C':append_year(out,(time->tm_year+1900)/100,no_pad?0:width,pad,plus,2);break;
			case 'd':append_number(out,time->tm_mday,field_width(no_pad,width,2),pad);break;
			case 'D':format_into(out,"%m/%d/%y",time,stamp);break;
			case 'e':append_number(out,time->tm_mday,field_width(no_pad,width,2),width<0?' ':pad);break;
			case 'F':format_into(out,"%Y-%m-%d",time,stamp);break;
			case 'g':iso_week(time,&iso_year,&iso_number);append_year(out,iso_year%100,no_pad?0:width,pad,plus,2);break;
			case 'G':iso_week(time,&iso_year,&iso_number);append_year(out,iso_year,no_pad?0:width,pad,plus,4);break;
			case 'H':append_number(out,time->tm_hour,field_width(no_pad,width,2),pad);break;
			case 'I':append_number(out,time->tm_hour%12?:12,field_width(no_pad,width,2),pad);break;
			case 'j':append_number(out,time->tm_yday+1,field_width(no_pad,width,3),pad);break;
			case 'k':append_number(out,time->tm_hour,field_width(no_pad,width,2),width<0?' ':pad);break;
			case 'l':append_number(out,time->tm_hour%12?:12,field_width(no_pad,width,2),width<0?' ':pad);break;
			case 'm':append_number(out,time->tm_mon+1,field_width(no_pad,width,2),pad);break;
			case 'M':append_number(out,time->tm_min,field_width(no_pad,width,2),pad);break;
			case 'n':append_char(out,'\n');break;
			case 'N':append_nsec(out,stamp->tv_nsec,no_pad?-1:width);break;
			case 'p':append_text(out,time->tm_hour<12?"AM":"PM",upper,swap,width,pad_set?pad:' ',no_pad);break;
			case 'P':append_text(out,time->tm_hour<12?"am":"pm",upper,swap,width,pad_set?pad:' ',no_pad);break;
			case 'q':append_number(out,time->tm_mon/3+1,field_width(no_pad,width,1),pad);break;
			case 'r':append_composite(out,"%I:%M:%S %p",time,stamp,upper,swap,width,pad_set?pad:' ',no_pad);break;
			case 'R':format_into(out,"%H:%M",time,stamp);break;
			case 's':append_number(out,stamp->tv_sec,no_pad?0:width<0?0:width,pad);break;
			case 'S':append_number(out,time->tm_sec,field_width(no_pad,width,2),pad);break;
			case 't':append_char(out,'\t');break;
			case 'T':format_into(out,"%H:%M:%S",time,stamp);break;
			case 'u':append_number(out,time->tm_wday?:7,field_width(no_pad,width,1),pad);break;
			case 'U':append_number(out,(time->tm_yday+7-time->tm_wday)/7,field_width(no_pad,width,2),pad);break;
			case 'V':iso_week(time,&iso_year,&iso_number);append_number(out,iso_number,field_width(no_pad,width,2),pad);break;
			case 'w':append_number(out,time->tm_wday,field_width(no_pad,width,1),pad);break;
			case 'W':append_number(out,(time->tm_yday+7-(time->tm_wday?time->tm_wday-1:6))/7,field_width(no_pad,width,2),pad);break;
			case 'x':format_into(out,"%m/%d/%y",time,stamp);break;
			case 'X':format_into(out,"%H:%M:%S",time,stamp);break;
			case 'y':append_number(out,(time->tm_year+1900)%100,field_width(no_pad,width,2),pad);break;
			case 'Y':append_year(out,time->tm_year+1900,no_pad?0:width,pad,plus,4);break;
			case 'z':{
				long offset=time->tm_gmtoff<0?-time->tm_gmtoff:time->tm_gmtoff;
				long hours=offset/3600,minutes=offset%3600/60,seconds=offset%60;
				char zone[16];
				char sign=time->tm_gmtoff<0?'-':'+';
				/* %:::z keeps only the fields that are needed. */
				if(colons==0)snprintf(zone,sizeof(zone),"%c%02ld%02ld",sign,hours,minutes);
				else if(colons==1)snprintf(zone,sizeof(zone),"%c%02ld:%02ld",sign,hours,minutes);
				else if(colons==2||seconds)snprintf(zone,sizeof(zone),"%c%02ld:%02ld:%02ld",sign,hours,minutes,seconds);
				else if(minutes)snprintf(zone,sizeof(zone),"%c%02ld:%02ld",sign,hours,minutes);
				else snprintf(zone,sizeof(zone),"%c%02ld",sign,hours);
				append(out,zone);
				break;
			}
			case 'Z':append_text(out,time->tm_zone?:"UTC",upper,swap,width,pad_set?pad:' ',no_pad);break;
			default:out->error=EINVAL;break;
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
	if(result.error)RET(result.error);
	RET(0);
}

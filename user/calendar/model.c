/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calendar-private.h"
#include<gui/i18n.h>
#include<stdio.h>
#include<string.h>
#include<time.h>

static bool calendar_leap(uint16_t year){
	return (year%4U==0U&&year%100U!=0U)||year%400U==0U;
}

unsigned calendar_month_days(uint16_t year,uint8_t month){
	static const uint8_t days[12]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(month<1U||month>12U)return 0;
	return days[month-1U]+(month==2U&&calendar_leap(year));
}

bool calendar_date_valid(calendar_date date){
	return date.year>=1U&&date.day>=1U&&date.day<=calendar_month_days(date.year,date.month);
}

/* Sakamoto's method, for the Gregorian calendar. */
unsigned calendar_weekday(calendar_date date){
	static const uint8_t offsets[12]={0,3,2,5,0,3,5,1,4,6,2,4};
	unsigned year=date.year;
	if(date.month<3U)year--;
	return (year+year/4U-year/100U+year/400U+offsets[(date.month-1U)%12U]+date.day)%7U;
}

size_t calendar_format(calendar_date date,char*buffer,size_t size){
	static const char*const weekdays[7]={
		N_("Sunday"),N_("Monday"),N_("Tuesday"),N_("Wednesday"),N_("Thursday"),N_("Friday"),N_("Saturday"),
	};
	static const char*const months[12]={
		N_("January"),N_("February"),N_("March"),N_("April"),N_("May"),N_("June"),
		N_("July"),N_("August"),N_("September"),N_("October"),N_("November"),N_("December"),
	};
	const char*weekday;
	int length;
	if(!buffer||!size)return 0;
	buffer[0]=0;
	if(!calendar_date_valid(date))return 0;
	weekday=_(weekdays[calendar_weekday(date)]);
	/* Chinese writes year, month and day, then the weekday. */
	if(!strncmp(gui_i18n_get_locale(),"zh",2))length=snprintf(
		buffer,size,"%u年%u月%u日 %s",(unsigned)date.year,(unsigned)date.month,(unsigned)date.day,weekday
	);
	else length=snprintf(
		buffer,size,"%s, %u %s %u",weekday,(unsigned)date.day,
		_(months[date.month-1U]),(unsigned)date.year
	);
	if(length<0||(size_t)length>=size){buffer[0]=0;return 0;}
	return (size_t)length;
}

calendar_date calendar_today(void){
	struct timespec realtime;
	time_t now;
	struct tm local;
	if(clock_gettime(CLOCK_REALTIME,&realtime)<0)return (calendar_date){1970,1,1};
	now=realtime.tv_sec;
	/* A missing zone file must not turn a valid wall clock into the epoch. */
	if(!localtime_r(&now,&local)&&!gmtime_r(&now,&local))
		return (calendar_date){1970,1,1};
	return (calendar_date){
		(uint16_t)(local.tm_year+1900),(uint8_t)(local.tm_mon+1),(uint8_t)local.tm_mday,
	};
}

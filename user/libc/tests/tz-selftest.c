/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<time.h>

extern char**environ;

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void use_zone(const char*setting){
	static char entry[128];
	static char*environment[2]={entry,NULL};
	snprintf(entry,sizeof(entry),"TZ=%s",setting);
	environ=environment;
	tzset();
}

static bool local_is(time_t value,int hour,int minute,long offset,const char*name,int dst){
	struct tm time;
	return localtime_r(&value,&time)&&time.tm_hour==hour&&time.tm_min==minute&&
		time.tm_gmtoff==offset&&time.tm_zone&&!strcmp(time.tm_zone,name)&&time.tm_isdst==dst;
}

static void test_fixed(void){
	struct tm time;
	char text[64];
	time_t value=0;
	use_zone("CST-8");
	check(local_is(0,8,0,28800,"CST",0),"an offset west of UTC is negative in TZ");
	check(localtime_r(&value,&time)&&strftime(text,sizeof(text),"%z %Z",&time)&&!strcmp(text,"+0800 CST"),
		"strftime prints the zone's offset and name");
	use_zone("<+0530>-5:30");
	check(local_is(0,5,30,19800,"+0530",0),"a quoted name and minutes in the offset");
	use_zone("Foo");
	check(local_is(0,0,0,0,"UTC",0),"a TZ without an offset reads as UTC");
	use_zone(":Asia/Taipei");
	check(local_is(0,0,0,0,"UTC",0),"a zoneinfo name reads as UTC");
}

static void test_northern(void){
	/* 2026-03-08 07:00 UTC and 2026-11-01 06:00 UTC. */
	use_zone("EST5EDT,M3.2.0,M11.1.0");
	check(local_is(1772953199,1,59,-18000,"EST",0),"standard time until the second Sunday of March");
	check(local_is(1772953200,3,0,-14400,"EDT",1),"02:00 standard time becomes 03:00 summer time");
	check(local_is(1793512799,1,59,-14400,"EDT",1),"summer time until the first Sunday of November");
	check(local_is(1793512800,1,0,-18000,"EST",0),"02:00 summer time becomes 01:00 standard time");
	use_zone("EST5EDT");
	check(local_is(1772953200,3,0,-14400,"EDT",1),"a summer zone without rules uses the default ones");
}

static void test_southern(void){
	/* 2026-01-01 00:00, 2026-04-04 16:00 and 2026-10-03 16:00 UTC. */
	use_zone("AEST-10AEDT,M10.1.0,M4.1.0/3");
	check(local_is(1767225600,11,0,39600,"AEDT",1),"summer spans the new year south of the equator");
	check(local_is(1775318400,2,0,36000,"AEST",0),"03:00 summer time becomes 02:00 standard time");
	check(local_is(1791043200,3,0,39600,"AEDT",1),"02:00 standard time becomes 03:00 summer time");
}

static void test_mktime(void){
	struct tm time={.tm_year=126,.tm_mon=9,.tm_mday=22,.tm_hour=2,.tm_isdst=-1};
	struct tm overflow={.tm_year=126,.tm_mon=12,.tm_mday=1};
	use_zone("CST-8");
	check(mktime(&time)==1792605600&&time.tm_mday==22&&time.tm_gmtoff==28800,"mktime reads a local wall time");
	check(timegm(&overflow)==1798761600&&overflow.tm_year==127&&overflow.tm_mon==0,"timegm carries months into years");
	use_zone("EST5EDT,M3.2.0,M11.1.0");
	time=(struct tm){.tm_year=126,.tm_mon=6,.tm_mday=1,.tm_hour=12,.tm_isdst=-1};
	check(mktime(&time)==1782921600&&time.tm_isdst==1,"mktime finds summer time on its own");
}

int main(void){
	test_fixed();
	test_northern();
	test_southern();
	test_mktime();
	printf("libc time zone self test: %u failed\n",failures);
	return failures?1:0;
}

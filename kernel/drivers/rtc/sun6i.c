/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner sun6i/sun8i RTC wall-clock provider. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<time.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/mmio.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/rtc.h>

#define SUN6I_RTC_YMD 0x10U
#define SUN6I_RTC_HMS 0x14U
#define RTC_DAY_MASK  0x1fU

typedef struct sun6i_rtc sun6i_rtc;
struct sun6i_rtc{uint8_t*base;};

static bool rtc_leap(unsigned year){return (year%4U==0&&year%100U!=0)||year%400U==0;}
static unsigned rtc_month_days(unsigned year,unsigned month){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(month==2&&rtc_leap(year))return 29;
	return month>=1&&month<=12?days[month-1]:0;
}
static uint64_t rtc_days_before_year(unsigned year){
	uint64_t y=year;
	return 365*y+y/4-y/100+y/400;
}
static int sun6i_rtc_read(device*dev,timespec*time){
	sun6i_rtc*d;
	uint32_t date,hms,date2,hms2;
	unsigned year,month,day,hour,minute,second;
	uint64_t days;
	if(unlikely(!dev||!(d=dev->data)||!d->base||!time))RET(EINVAL);
	/* A date and time crossing a second boundary must be sampled again. */
	do{
		date=mmio_read32(d->base+SUN6I_RTC_YMD);
		hms=mmio_read32(d->base+SUN6I_RTC_HMS);
		date2=mmio_read32(d->base+SUN6I_RTC_YMD);
		hms2=mmio_read32(d->base+SUN6I_RTC_HMS);
	}while(date!=date2||hms!=hms2);
	year=1970U+((date>>16)&0x3fU);
	month=(date>>8)&0x0fU;
	day=date&RTC_DAY_MASK;
	hour=(hms>>16)&0x1fU;
	minute=(hms>>8)&0x3fU;
	second=hms&0x3fU;
	if(month<1||month>12||day<1||day>rtc_month_days(year,month)||
		hour>23||minute>59||second>59)RET(EIO);
	days=rtc_days_before_year(year)-rtc_days_before_year(1970);
	for(unsigned m=1;m<month;m++)days+=rtc_month_days(year,m);
	days+=day-1;
	time->tv_sec=(time_t)(days*86400ULL+hour*3600U+minute*60U+second);
	time->tv_nsec=0;
	return 0;
}

static int sun6i_rtc_probe(device*dev){
	sun6i_rtc*d;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x18))RET(ENODEV);
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	if((r=rtc_register(dev,sun6i_rtc_read))!=0&&r!=EEXIST)return r;
	dev_info(dev,"Allwinner sun6i/sun8i RTC");
	return 0;
}

static of_match sun6i_rtc_of_match[]={
	{"allwinner,sun6i-a31-rtc",NULL},
	{"allwinner,sun8i-a23-rtc",NULL},
	{"allwinner,sun8i-h3-rtc",NULL},
	{"allwinner,sun8i-r40-rtc",NULL},
	{NULL,NULL},
};
static driver sun6i_rtc_driver={
	.id="sun6i-rtc",.name="Allwinner sun6i/sun8i RTC",.type=DRIVER_GENERIC,
	.data_size=sizeof(sun6i_rtc),.probe=sun6i_rtc_probe,.of=sun6i_rtc_of_match,
	.features={.mmio=true,.translatable=true},
};
REGISTER_DRIVER(sun6i_rtc_driver);

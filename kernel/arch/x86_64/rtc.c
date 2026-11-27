/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<time.h>
#include<platform.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/firmware/acpi-boot.h>
#include<kernel/mm/memory.h>
#include<kernel/time/rtc.h>

static spinlock cmos_lock=spinlock_initiator;
static uint8_t century;
static device cmos_device={.id="cmos-rtc"};

static uint8_t cmos_read(uint8_t reg){x86_out8(0x70,reg|0x80);return x86_in8(0x71);}
static void cmos_write(uint8_t reg,uint8_t value){x86_out8(0x70,reg|0x80);x86_out8(0x71,value);}
static unsigned decode(unsigned value,bool binary){return binary?value:(value&15)+(value>>4)*10;}
static unsigned encode(unsigned value,bool binary){return binary?value:(value%10)|((value/10)<<4);}

static unsigned month_days(unsigned year,unsigned month){
	static const uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	return month==1&&year%4==0&&(year%100!=0||year%400==0)?29:days[month];
}

static time_t calendar_time(const struct tm*calendar){
	unsigned year=calendar->tm_year+1900;
	time_t days=0;
	for(unsigned y=1970;y<year;y++)days+=y%4==0&&(y%100!=0||y%400==0)?366:365;
	for(unsigned month=0;month<calendar->tm_mon;month++)days+=month_days(year,month);
	return (days+calendar->tm_mday-1)*86400+calendar->tm_hour*3600+calendar->tm_min*60+calendar->tm_sec;
}

static int time_calendar(time_t value,struct tm*calendar){
	if(value<0||value>INT64_C(253402300799))return ERANGE;
	unsigned year=1970,month=0;
	time_t days=value/86400;
	for(unsigned span;(span=year%4==0&&(year%100!=0||year%400==0)?366:365)<=days;year++)days-=span;
	while(days>=month_days(year,month))days-=month_days(year,month++);
	calendar->tm_year=year-1900,calendar->tm_mon=month,calendar->tm_mday=days+1;
	calendar->tm_hour=value%86400/3600,calendar->tm_min=value%3600/60,calendar->tm_sec=value%60;
	return 0;
}

static int cmos_get_time(device*dev,timespec*time){
	(void)dev;
	uintn_t flags=spinlock_lock_irqsave(&cmos_lock);
	struct tm calendar={0};
	int result=ETIMEDOUT;
	for(unsigned retry=0;retry<100000;retry++){
		if(cmos_read(0x0a)&0x80){cpu_relax();continue;}
		unsigned sec=cmos_read(0),min=cmos_read(2),hour=cmos_read(4);
		unsigned day=cmos_read(7),month=cmos_read(8),year=cmos_read(9);
		unsigned era=century?cmos_read(century):0,control=cmos_read(0x0b);
		if(cmos_read(0x0a)&0x80||sec!=cmos_read(0))continue;
		bool binary=control&4,pm=hour&0x80;
		calendar.tm_sec=decode(sec,binary),calendar.tm_min=decode(min,binary);
		calendar.tm_hour=decode(hour&0x7f,binary);
		if(!(control&2))calendar.tm_hour=calendar.tm_hour%12+(pm?12:0);
		calendar.tm_mday=decode(day,binary),calendar.tm_mon=decode(month,binary)-1;
		year=decode(year,binary),era=decode(era,binary);
		calendar.tm_year=era>=19?era*100+year-1900:year+(year<70?100:0);
		result=calendar.tm_year<70||calendar.tm_year>8099||calendar.tm_sec>59||
			calendar.tm_min>59||calendar.tm_hour>23||calendar.tm_mon<0||calendar.tm_mon>11||
			calendar.tm_mday<1||calendar.tm_mday>month_days(calendar.tm_year+1900,calendar.tm_mon)?ENODATA:0;
		break;
	}
	x86_out8(0x70,0);
	spinlock_unlock_irqrestore(&cmos_lock,flags);
	if(result)return result;
	time->tv_sec=calendar_time(&calendar),time->tv_nsec=0;
	return 0;
}

static int cmos_set_time(device*dev,const timespec*time){
	(void)dev;
	struct tm calendar;
	CHKRET(time_calendar(time->tv_sec,&calendar));
	unsigned year=calendar.tm_year+1900;
	if(year<1970||year>(century?9999:2069))return ERANGE;
	uintn_t flags=spinlock_lock_irqsave(&cmos_lock);
	uint8_t control=cmos_read(0x0b),divider=cmos_read(0x0a);
	bool binary=control&4;
	unsigned hour=calendar.tm_hour;
	if(!(control&2))hour=(hour%12?:12);
	hour=encode(hour,binary);
	if(!(control&2)&&calendar.tm_hour>=12)hour|=0x80;
	cmos_write(0x0b,control|0x80);
	cmos_write(0x0a,divider|0x70);
	cmos_write(9,encode(year%100,binary));
	cmos_write(8,encode(calendar.tm_mon+1,binary));
	cmos_write(7,encode(calendar.tm_mday,binary));
	cmos_write(4,hour);
	cmos_write(2,encode(calendar.tm_min,binary));
	cmos_write(0,encode(calendar.tm_sec,binary));
	if(century)cmos_write(century,encode(year/100,binary));
	cmos_write(0x0b,control);
	cmos_write(0x0a,divider);
	x86_out8(0x70,0);
	spinlock_unlock_irqrestore(&cmos_lock,flags);
	return 0;
}

static void x86_rtc_init(void){
	size_t size;
	uint64_t phys=acpi_boot_find_table("FACP",&size);
	if(!phys||size<116)return;
	uint8_t*table=(void*)mm_map_kernel_phy_mem(phys,size,MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_RO});
	if(!table||(*(uint16_t*)(table+109)&BIT(5)))return;
	century=table[108]<0x80?table[108]:0;
	static const rtc_ops ops={.read_time=cmos_get_time,.set_time=cmos_set_time};
	int result=rtc_register_ops(&cmos_device,&ops);
	if(result)log_warn("CMOS RTC registration failed: %d",result);
}
REGISTER_TASK_INIT(x86_rtc_init);

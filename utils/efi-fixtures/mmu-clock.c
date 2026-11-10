/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mmu-clock.h"

#define CLOCK_PROBE_COUNTER_MASK UINT64_C(0x00ffffffffffffff)
#define CLOCK_PROBE_OFFSET_SECONDS UINT64_C(60)

static bool time_seconds(const efi_time*time,uint64_t*seconds){
	static const unsigned month_days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(time->year<1900||time->year>9999||!time->month||time->month>12||!time->day)return false;
	bool leap=!(time->year%4)&&((time->year%100)||!(time->year%400));
	unsigned limit=month_days[time->month-1]+(time->month==2&&leap);
	if(time->day>limit||time->hour>23||time->minute>59||time->second>59)return false;
	uint64_t years=time->year-1;
	uint64_t days=365*years+years/4-years/100+years/400+time->day-1;
	for(unsigned month=1;month<time->month;month++)days+=month_days[month-1]+(month==2&&leap);
	*seconds=days*86400+time->hour*3600U+time->minute*60U+time->second;
	return true;
}

bool efi_handoff_clock_start(efi_runtime_services*services,efi_handoff_clock_probe*probe){
	if(!services||!services->get_time||!probe)return false;
	*probe=(efi_handoff_clock_probe){0};
	uint64_t offset;
	__asm__ volatile(
		"isb; mrs %0,cntpct_el0; mrs %1,cntfrq_el0; mrs %2,cntvoff_el2"
		:"=r"(probe->physical_before),"=r"(probe->frequency),"=r"(offset)::"memory"
	);
	if(!probe->frequency||probe->frequency>UINT64_MAX/CLOCK_PROBE_OFFSET_SECONDS)return false;
	if(services->get_time(&probe->before,NULL)!=EFI_SUCCESS)return false;
	__asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(probe->physical_counter)::"memory");
	offset+=probe->frequency*CLOCK_PROBE_OFFSET_SECONDS;
	__asm__ volatile("msr cntvoff_el2,%0; isb"::"r"(offset):"memory");
	return true;
}

bool efi_handoff_clock_verify(efi_runtime_services*services,const efi_handoff_clock_probe*probe){
	if(!services||!services->get_time||!probe||!probe->frequency)return false;
	efi_time after={0};
	uint64_t physical_before;
	__asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(physical_before)::"memory");
	if(services->get_time(&after,NULL)!=EFI_SUCCESS)return false;
	uint64_t physical,before_seconds,after_seconds;
	__asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(physical)::"memory");
	if(!time_seconds(&probe->before,&before_seconds)||!time_seconds(&after,&after_seconds)||after_seconds<before_seconds)return false;
	uint64_t minimum=((physical_before-probe->physical_counter)&CLOCK_PROBE_COUNTER_MASK)/probe->frequency;
	uint64_t maximum=((physical-probe->physical_before)&CLOCK_PROBE_COUNTER_MASK)/probe->frequency;
	uint64_t reported=after_seconds-before_seconds;
	if(after.timezone!=probe->before.timezone||after.daylight!=probe->before.daylight)return false;
	return reported<=maximum+2&&minimum<=reported+2;
}

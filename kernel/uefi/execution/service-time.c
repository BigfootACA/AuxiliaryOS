/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"service-time.h"
#include<kernel/time/rtc.h>

/* All domains access one platform RTC, including its timezone context. */
static mutex time_lock=mutex_initiator("efi-time");
static int16_t time_timezone=EFI_UNSPECIFIED_TIMEZONE;
static uint8_t time_daylight;
static int16_t alarm_timezone=EFI_UNSPECIFIED_TIMEZONE;
static uint8_t alarm_daylight;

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

static efi_status rtc_status(int status){
	if(!status)return EFI_SUCCESS;
	if(status==EINVAL)return EFI_INVALID_PARAMETER;
	if(status==ENOTSUP)return EFI_UNSUPPORTED;
	return EFI_DEVICE_ERROR;
}

static bool time_output_valid(mm_struct*mm,uintn_t address,size_t size){
	list*node;
	if(!address||address<VIRT_USER_START||size>VIRT_USER_END||address>VIRT_USER_END-size)return false;
	uintn_t end=address+size;
	spinlock_lock(&mm->lock);
	for(node=list_first(mm->areas);node;node=list_next(node)){
		container_val(area,node,vm_area,node);
		if(area->end<=address)continue;
		if(area->start>address||!(area->prot&VM_WRITE))break;
		address=MIN(end,area->end);
		if(address==end)break;
	}
	spinlock_unlock(&mm->lock);
	return address==end;
}

static efi_status get_time(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	timespec now;
	efi_time value;
	efi_time_capabilities caps;
	memzero(&caps,sizeof(caps));
	caps.resolution=1;
	if(!time_output_valid(mm,args[0],sizeof(value))||(args[1]&&!time_output_valid(mm,args[1],sizeof(caps))))
		return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&time_lock);
	int status=rtc_read_time(&now);
	if(!status&&!efi_time_from_timespec(&now,time_timezone,time_daylight,&value))status=EIO;
	mutex_unlock(&time_lock);
	if(status)return rtc_status(status);
	if(mm_copy_to_user(mm,args[0],&value,sizeof(value)))return EFI_INVALID_PARAMETER;
	if(args[1]&&mm_copy_to_user(mm,args[1],&caps,sizeof(caps)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status set_time(efi_execution*image,const uint64_t*args){
	efi_time value;
	timespec time;
	if(!args[0]||mm_copy_from_user(image->domain->mm,&value,args[0],sizeof(value)))return EFI_INVALID_PARAMETER;
	if(!efi_time_to_timespec(&value,&time))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&time_lock);
	int status=rtc_set_time(&time);
	if(!status)time_timezone=value.timezone,time_daylight=value.daylight;
	mutex_unlock(&time_lock);
	return rtc_status(status);
}

static efi_status get_wakeup_time(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	rtc_alarm alarm;
	efi_time value;
	if(
		!time_output_valid(mm,args[0],sizeof(bool))||!time_output_valid(mm,args[1],sizeof(bool))||
		!time_output_valid(mm,args[2],sizeof(value))
	)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&time_lock);
	int status=rtc_read_alarm(&alarm);
	if(!status&&!efi_time_from_timespec(&alarm.time,alarm_timezone,alarm_daylight,&value))status=EIO;
	mutex_unlock(&time_lock);
	if(status)return rtc_status(status);
	if(
		mm_copy_to_user(mm,args[0],&alarm.enabled,sizeof(alarm.enabled))||
		mm_copy_to_user(mm,args[1],&alarm.pending,sizeof(alarm.pending))||
		mm_copy_to_user(mm,args[2],&value,sizeof(value))
	)return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status set_wakeup_time(efi_execution*image,const uint64_t*args){
	bool enabled=(uint8_t)args[0]!=0;
	efi_time value;
	timespec time;
	if(enabled){
		if(!args[1]||mm_copy_from_user(image->domain->mm,&value,args[1],sizeof(value)))return EFI_INVALID_PARAMETER;
		if(!efi_time_to_timespec(&value,&time))return EFI_INVALID_PARAMETER;
	}
	mutex_lock_uninterruptible(&time_lock);
	int status;
	if(enabled){
		rtc_alarm alarm={.time=time,.enabled=true,.pending=false};
		status=rtc_set_alarm(&alarm);
		if(!status)alarm_timezone=value.timezone,alarm_daylight=value.daylight;
	}else status=rtc_alarm_enable(false);
	mutex_unlock(&time_lock);
	return rtc_status(status);
}

efi_status efi_service_time(efi_execution*image,efi_service_id service,const uint64_t*args){
	if(!image||!image->domain||!image->domain->mm||!args)return EFI_INVALID_PARAMETER;
	switch(service){
		case EFI_SVC_GET_TIME:return get_time(image,args);
		case EFI_SVC_SET_TIME:return set_time(image,args);
		case EFI_SVC_GET_WAKEUP_TIME:return get_wakeup_time(image,args);
		case EFI_SVC_SET_WAKEUP_TIME:return set_wakeup_time(image,args);
		default:return EFI_UNSUPPORTED;
	}
}

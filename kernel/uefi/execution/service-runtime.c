/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/time/timer.h>
#include<kernel/time/rtc.h>
#include<time.h>

static efi_status copy_runtime_name(mm_struct*mm,uintn_t address,size_t limit,bool allow_empty,char16**name){
	if(!address||limit<sizeof(char16)||address>UINTN_MAX-sizeof(char16)*EFI_VARIABLE_NAME_MAX)return EFI_INVALID_PARAMETER;
	char16*buffer=calloc(EFI_VARIABLE_NAME_MAX,sizeof(char16));
	if(!buffer)return EFI_OUT_OF_RESOURCES;
	size_t characters=MIN(limit/sizeof(char16),EFI_VARIABLE_NAME_MAX);
	for(size_t i=0;i<characters;i++){
		if(mm_copy_from_user(mm,&buffer[i],address+i*sizeof(char16),sizeof(char16))){
			free(buffer);
			return EFI_INVALID_PARAMETER;
		}
		if(!buffer[i]){
			if(!i&&!allow_empty){
				free(buffer);
				return EFI_INVALID_PARAMETER;
			}
			*name=buffer;
			return EFI_SUCCESS;
		}
	}
	free(buffer);
	return EFI_INVALID_PARAMETER;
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
	uint64_t m=month;
	y-=m<=2;
	int64_t era=(y>=0?y:y-399)/400;
	uint64_t yoe=(uint64_t)(y-era*400);
	uint64_t doy=(153*((int64_t)m+(m>2?-3:9))+2)/5+day-1;
	uint64_t doe=yoe*365+yoe/4-yoe/100+doy;
	return era*146097+(int64_t)doe-719468;
}

static bool efi_time_to_timespec(const efi_time*value,timespec*result){
	int64_t seconds;
	if(!value||!result||value->year<1900||value->year>9999||value->month<1||value->month>12||
		value->day<1||value->day>31||value->hour>23||value->minute>59||value->second>59||
		value->nanosecond>=1000000000||(value->daylight&~(EFI_TIME_ADJUST_DAYLIGHT|EFI_TIME_IN_DAYLIGHT)))return false;
	uint8_t days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	bool leap=!(value->year%4)&&(value->year%100||!(value->year%400));
	if(value->day>(value->month==2?days[1]+leap:days[value->month-1]))return false;
	seconds=days_from_civil(value->year,value->month,value->day)*86400+
		value->hour*3600+value->minute*60+value->second;
	if(value->timezone!=EFI_UNSPECIFIED_TIMEZONE){
		if(value->timezone<-1440||value->timezone>1440)return false;
		seconds+=(int64_t)value->timezone*60;
	}
	if((value->daylight&EFI_TIME_IN_DAYLIGHT)&&seconds>3600)seconds-=3600;
	result->tv_sec=seconds;
	result->tv_nsec=value->nanosecond;
	return true;
}

static efi_status rtc_status(int status){
	if(!status)return EFI_SUCCESS;
	if(status==EINVAL)return EFI_INVALID_PARAMETER;
	if(status==ENOTSUP)return EFI_UNSUPPORTED;
	return EFI_DEVICE_ERROR;
}

static efi_status get_time(efi_execution*image,const uint64_t*args){
	timespec now;
	efi_time value={0};
	efi_time_capabilities caps={.resolution=1,.accuracy=0,.sets_to_zero=false};
	if(!args[0])return EFI_INVALID_PARAMETER;
	if(kernel_clock_gettime(CLOCK_REALTIME,&now))return EFI_DEVICE_ERROR;
	if(now.tv_sec<INT64_C(-2208988800)||now.tv_sec>INT64_C(253402300799)||now.tv_nsec<0||now.tv_nsec>=1000000000)
		return EFI_DEVICE_ERROR;
	int64_t days=now.tv_sec/86400,seconds=now.tv_sec%86400;
	if(seconds<0){
		days--;
		seconds+=86400;
	}
	civil_from_days(days,&value.year,&value.month,&value.day);
	value.hour=seconds/3600;
	value.minute=(seconds%3600)/60;
	value.second=seconds%60;
	value.nanosecond=now.tv_nsec;
	value.timezone=EFI_UNSPECIFIED_TIMEZONE;
	value.daylight=0;
	if(mm_copy_to_user(image->domain->mm,args[0],&value,sizeof(value)))return EFI_INVALID_PARAMETER;
	if(args[1]&&mm_copy_to_user(image->domain->mm,args[1],&caps,sizeof(caps)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status set_time(efi_execution*image,const uint64_t*args){
	efi_time value;
	timespec time;
	if(!args[0]||mm_copy_from_user(image->domain->mm,&value,args[0],sizeof(value)))return EFI_INVALID_PARAMETER;
	if(!efi_time_to_timespec(&value,&time))return EFI_INVALID_PARAMETER;
	return rtc_status(rtc_set_time(&time));
}

static efi_status get_wakeup_time(efi_execution*image,const uint64_t*args){
	rtc_alarm alarm;
	efi_time value={0};
	if(!args[0]||!args[1]||!args[2])return EFI_INVALID_PARAMETER;
	int status=rtc_read_alarm(&alarm);
	if(status)return rtc_status(status);
	if(alarm.time.tv_sec<INT64_C(-2208988800)||alarm.time.tv_sec>INT64_C(253402300799))return EFI_DEVICE_ERROR;
	int64_t days=alarm.time.tv_sec/86400,seconds=alarm.time.tv_sec%86400;
	if(seconds<0){
		days--;
		seconds+=86400;
	}
	civil_from_days(days,&value.year,&value.month,&value.day);
	value.hour=seconds/3600;
	value.minute=(seconds%3600)/60;
	value.second=seconds%60;
	value.nanosecond=alarm.time.tv_nsec;
	value.timezone=EFI_UNSPECIFIED_TIMEZONE;
	bool enabled=alarm.enabled,pending=alarm.pending;
	if(mm_copy_to_user(image->domain->mm,args[0],&enabled,sizeof(enabled))||
		mm_copy_to_user(image->domain->mm,args[1],&pending,sizeof(pending))||
		mm_copy_to_user(image->domain->mm,args[2],&value,sizeof(value)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status set_wakeup_time(efi_execution*image,const uint64_t*args){
	bool enabled;
	if(!args[0]||mm_copy_from_user(image->domain->mm,&enabled,args[0],sizeof(enabled)))return EFI_INVALID_PARAMETER;
	if(!enabled)return rtc_status(rtc_alarm_enable(false));
	if(!args[1])return EFI_INVALID_PARAMETER;
	efi_time value;
	timespec time;
	if(mm_copy_from_user(image->domain->mm,&value,args[1],sizeof(value))||!efi_time_to_timespec(&value,&time))return EFI_INVALID_PARAMETER;
	rtc_alarm alarm={.time=time,.enabled=true,.pending=false};
	int status=rtc_set_alarm(&alarm);
	if(status)return rtc_status(status);
	return rtc_status(rtc_alarm_enable(true));
}

static efi_status get_variable(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	char16*name=NULL;
	efi_guid guid;
	uint32_t attributes=0;
	uintn_t size=0;
	void*data=NULL;
	efi_status status;
	if(!args[1]||!args[3])return EFI_INVALID_PARAMETER;
	status=copy_runtime_name(mm,args[0],EFI_VARIABLE_NAME_MAX*sizeof(char16),false,&name);
	if(status!=EFI_SUCCESS)return status;
	if(mm_copy_from_user(mm,&guid,args[1],sizeof(guid))||mm_copy_from_user(mm,&size,args[3],sizeof(size))){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	if(args[4]&&size&&!(data=malloc(MIN(size,EFI_VARIABLE_DATA_MAX)))){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	status=efi_variable_get(image->domain,name,&guid,&attributes,&size,data);
	if(status==EFI_SUCCESS||status==EFI_BUFFER_TOO_SMALL){
		if(mm_copy_to_user(mm,args[3],&size,sizeof(size))||
			(args[2]&&mm_copy_to_user(mm,args[2],&attributes,sizeof(attributes))))status=EFI_INVALID_PARAMETER;
		else if(status==EFI_SUCCESS&&mm_copy_to_user(mm,args[4],data,size))status=EFI_INVALID_PARAMETER;
	}
done:
	free(data);
	free(name);
	return status;
}

static efi_status next_variable(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	uintn_t size;
	char16*name=NULL;
	efi_guid guid;
	efi_status status;
	if(!args[0]||!args[1]||!args[2])return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(mm,&size,args[0],sizeof(size))||mm_copy_from_user(mm,&guid,args[2],sizeof(guid)))
		return EFI_INVALID_PARAMETER;
	status=copy_runtime_name(mm,args[1],size,true,&name);
	if(status!=EFI_SUCCESS)return status;
	status=efi_variable_next(image->domain,&size,name,&guid);
	if(status==EFI_SUCCESS||status==EFI_BUFFER_TOO_SMALL){
		if(mm_copy_to_user(mm,args[0],&size,sizeof(size)))status=EFI_INVALID_PARAMETER;
		else if(status==EFI_SUCCESS){
			if(mm_copy_to_user(mm,args[1],name,size)||mm_copy_to_user(mm,args[2],&guid,sizeof(guid)))
				status=EFI_INVALID_PARAMETER;
		}
	}
	free(name);
	return status;
}

static efi_status set_variable(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	char16*name=NULL;
	efi_guid guid;
	void*data=NULL;
	efi_status status;
	if(!args[1]||args[2]>UINT32_MAX||args[3]>EFI_VARIABLE_DATA_MAX||(args[3]&&!args[4]))return EFI_INVALID_PARAMETER;
	status=copy_runtime_name(mm,args[0],EFI_VARIABLE_NAME_MAX*sizeof(char16),false,&name);
	if(status!=EFI_SUCCESS)return status;
	if(mm_copy_from_user(mm,&guid,args[1],sizeof(guid))){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	if(args[3]){
		if(!(data=malloc(args[3]))){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		if(mm_copy_from_user(mm,data,args[4],args[3])){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	status=efi_variable_set(image->domain,name,&guid,(uint32_t)args[2],args[3],data);
done:
	free(data);
	free(name);
	return status;
}

efi_status efi_service_runtime(efi_execution*image,efi_service_id service,const uint64_t*args){
	if(!image||!image->domain||!args)return EFI_INVALID_PARAMETER;
	mm_struct*mm=image->domain->mm;
	if(service==EFI_SVC_GET_TIME)return get_time(image,args);
	if(service==EFI_SVC_SET_TIME)return set_time(image,args);
	if(service==EFI_SVC_GET_WAKEUP_TIME)return get_wakeup_time(image,args);
	if(service==EFI_SVC_SET_WAKEUP_TIME)return set_wakeup_time(image,args);
	if(service==EFI_SVC_GET_VARIABLE)return get_variable(image,args);
	if(service==EFI_SVC_GET_NEXT_VARIABLE_NAME)return next_variable(image,args);
	if(service==EFI_SVC_SET_VARIABLE)return set_variable(image,args);
	if(service==EFI_SVC_GET_NEXT_HIGH_MONOTONIC_COUNT){
		uint32_t value;
		if(!args[0])return EFI_INVALID_PARAMETER;
		mutex_lock_uninterruptible(&image->domain->lock);
		if(image->domain->state!=EFI_DOMAIN_LIVE){
			mutex_unlock(&image->domain->lock);
			return EFI_ABORTED;
		}
		value=++image->domain->monotonic_count;
		mutex_unlock(&image->domain->lock);
		return mm_copy_to_user(mm,args[0],&value,sizeof(value))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	if(service==EFI_SVC_QUERY_VARIABLE_INFO){
		uint64_t max,remaining,variable_max;
		if(args[0]>UINT32_MAX||!args[1]||!args[2]||!args[3])return EFI_INVALID_PARAMETER;
		efi_status status=efi_variable_query(image->domain,args[0],&max,&remaining,&variable_max);
		if(status!=EFI_SUCCESS)return status;
		if(mm_copy_to_user(mm,args[1],&max,sizeof(max))||mm_copy_to_user(mm,args[2],&remaining,sizeof(remaining))||
			mm_copy_to_user(mm,args[3],&variable_max,sizeof(variable_max)))return EFI_INVALID_PARAMETER;
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}

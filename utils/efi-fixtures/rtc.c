/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t i=0;i<size;i++)output[i]=(uint8_t)value;
	return destination;
}

static bool time_equal(const efi_time*left,const efi_time*right){
	return left->year==right->year&&left->month==right->month&&left->day==right->day&&
		left->hour==right->hour&&left->minute==right->minute&&left->second==right->second&&
		left->timezone==right->timezone&&left->daylight==right->daylight;
}

static bool roundtrip(efi_runtime_services*runtime,int16_t timezone,uint8_t daylight){
	efi_time wanted={
		.year=2024,
		.month=2,
		.day=29,
		.hour=12,
		.minute=30,
		.second=15,
		.timezone=timezone,
		.daylight=daylight,
	};
	efi_time actual;
	if(runtime->set_time(&wanted)!=EFI_SUCCESS||runtime->get_time(&actual,NULL)!=EFI_SUCCESS)return false;
	/* Permit scheduling delay, but never a timezone/daylight displacement. */
	if(actual.second<wanted.second||actual.second>wanted.second+2)return false;
	wanted.second=actual.second;
	return time_equal(&wanted,&actual)&&actual.nanosecond<1000000000;
}

static efi_status alarm_tests(efi_system_table*system){
	efi_runtime_services*runtime=system->runtime_services;
	efi_time now,alarm,actual,sentinel={.year=2345};
	bool enabled=false,pending=false;
	if(runtime->set_wakeup_time(false,NULL)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(runtime->set_wakeup_time(true,NULL)!=EFI_INVALID_PARAMETER||
		runtime->set_wakeup_time(true,(void*)1)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	if(runtime->get_time(&now,NULL)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	alarm=now;
	alarm.second+=2;
	alarm.nanosecond=0;
	if(runtime->set_wakeup_time(true,&alarm)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(runtime->get_wakeup_time(&enabled,&pending,&actual)!=EFI_SUCCESS||!enabled||pending||!time_equal(&alarm,&actual))
		return EFI_COMPROMISED_DATA;
	enabled=pending=false;
	if(runtime->get_wakeup_time(&enabled,(void*)1,&sentinel)!=EFI_INVALID_PARAMETER||enabled||pending||sentinel.year!=2345)
		return EFI_COMPROMISED_DATA;
	if(runtime->get_wakeup_time(NULL,&pending,&actual)!=EFI_INVALID_PARAMETER||
		runtime->get_wakeup_time(&enabled,NULL,&actual)!=EFI_INVALID_PARAMETER||
		runtime->get_wakeup_time(&enabled,&pending,NULL)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	if(system->boot_services->stall(2500000)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(runtime->get_wakeup_time(&enabled,&pending,&actual)!=EFI_SUCCESS||!enabled||!pending||!time_equal(&alarm,&actual))
		return EFI_COMPROMISED_DATA;
	if(system->boot_services->stall(10000)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(runtime->get_wakeup_time(&enabled,&pending,&actual)!=EFI_SUCCESS||!pending)return EFI_COMPROMISED_DATA;
	if(runtime->set_wakeup_time(false,(void*)1)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(runtime->get_wakeup_time(&enabled,&pending,&actual)!=EFI_SUCCESS||enabled||pending||!time_equal(&alarm,&actual))
		return EFI_COMPROMISED_DATA;
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle handle,efi_system_table*system){
	static const int16_t zones[]={480,-480,1440,-1440,EFI_UNSPECIFIED_TIMEZONE};
	efi_time saved,actual,invalid={.year=2023,.month=2,.day=29,.timezone=0};
	union{
		efi_time_capabilities value;
		uint8_t bytes[sizeof(efi_time_capabilities)];
	}capabilities;
	efi_runtime_services*runtime;
	efi_status status=EFI_SUCCESS;
	if(!handle||!system||!(runtime=system->runtime_services))return EFI_LOAD_ERROR;
	memset(&capabilities,0xA5,sizeof(capabilities));
	if(runtime->get_time(&saved,&capabilities.value)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(!capabilities.value.resolution||capabilities.value.accuracy||capabilities.value.sets_to_zero)return EFI_COMPROMISED_DATA;
	for(size_t i=offsetof(efi_time_capabilities,sets_to_zero)+sizeof(bool);i<sizeof(capabilities);i++)
		if(capabilities.bytes[i])return EFI_COMPROMISED_DATA;
	if(runtime->get_time(NULL,NULL)!=EFI_INVALID_PARAMETER||runtime->set_time(NULL)!=EFI_INVALID_PARAMETER||
		runtime->set_time((void*)1)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	actual=(efi_time){.year=2345};
	if(runtime->get_time(&actual,(void*)1)!=EFI_INVALID_PARAMETER||actual.year!=2345)return EFI_COMPROMISED_DATA;
	if(runtime->get_time((void*)1,NULL)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	for(size_t i=0;i<sizeof(zones)/sizeof(zones[0]);i++){
		if(!roundtrip(runtime,zones[i],0)||!roundtrip(runtime,zones[i],EFI_TIME_ADJUST_DAYLIGHT|EFI_TIME_IN_DAYLIGHT)){
			status=EFI_COMPROMISED_DATA;
			goto restore;
		}
	}
	if(runtime->set_time(&invalid)!=EFI_INVALID_PARAMETER){
		status=EFI_COMPROMISED_DATA;
		goto restore;
	}
	invalid=(efi_time){.year=9999,.month=12,.day=31};
	if(runtime->set_time(&invalid)!=EFI_DEVICE_ERROR){
		status=EFI_COMPROMISED_DATA;
		goto restore;
	}
	if(runtime->get_time(&actual,NULL)!=EFI_SUCCESS||actual.year!=2024||actual.month!=2||actual.day!=29||
		actual.timezone!=EFI_UNSPECIFIED_TIMEZONE||actual.daylight!=(EFI_TIME_ADJUST_DAYLIGHT|EFI_TIME_IN_DAYLIGHT)){
		status=EFI_COMPROMISED_DATA;
		goto restore;
	}
	status=alarm_tests(system);
restore:
	if(runtime->set_wakeup_time(false,NULL)!=EFI_SUCCESS)status=EFI_DEVICE_ERROR;
	if(runtime->set_time(&saved)!=EFI_SUCCESS)status=EFI_DEVICE_ERROR;
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI RTC service probe passed\r\n");
}

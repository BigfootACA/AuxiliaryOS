/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-time"
#include"execution-private.h"
#include"service-time.h"
#include<kernel/time/rtc.h>
#include<kernel/core/log.h>

/* All domains access one platform RTC, including its timezone context. */
static mutex time_lock=mutex_initiator("efi-time");
static int16_t time_timezone=EFI_UNSPECIFIED_TIMEZONE;
static uint8_t time_daylight;
static int16_t alarm_timezone=EFI_UNSPECIFIED_TIMEZONE;
static uint8_t alarm_daylight;

static efi_status rtc_status(int status){
	if(!status)return EFI_SUCCESS;
	if(status==EINVAL)return EFI_INVALID_PARAMETER;
	if(status==ENOTSUP)return EFI_UNSUPPORTED;
	return EFI_DEVICE_ERROR;
}

void efi_service_time_snapshot(efi_clock_snapshot*snapshot,efi_clock_counter source){
	if(!snapshot)return;
	memzero(snapshot,sizeof(*snapshot));
	snapshot->status=EFI_UNSUPPORTED;
	snapshot->counter_source=source;
	if(!efi_clock_counter_valid(source)){
		snapshot->status=EFI_INVALID_PARAMETER;
		return;
	}
#if defined(__aarch64__)
	mutex_lock_uninterruptible(&time_lock);
	uint64_t before,after,frequency;
	if(!efi_clock_counter_read(source,&before)){
		mutex_unlock(&time_lock);
		return;
	}
	int status=rtc_read_time(&snapshot->utc);
	if(!efi_clock_counter_read(source,&after)){
		mutex_unlock(&time_lock);
		return;
	}
	__asm__ __volatile__("mrs %0,cntfrq_el0":"=r"(frequency));
	snapshot->counter=efi_clock_counter_midpoint(before,after);
	snapshot->counter_mask=EFI_ARM64_COUNTER_MASK;
	snapshot->frequency=(uint32_t)frequency;
	snapshot->timezone=time_timezone;
	snapshot->daylight=time_daylight;
	snapshot->capabilities.resolution=1;
	efi_time value;
	if(!status&&!efi_time_from_timespec(&snapshot->utc,time_timezone,time_daylight,&value))status=EIO;
	if(!status&&!snapshot->frequency)status=ENOTSUP;
	snapshot->status=rtc_status(status);
	snapshot->valid=!status;
	log_debug("runtime clock %lld.%09lld from the RTC, status %d",
		(long long)snapshot->utc.tv_sec,(long long)snapshot->utc.tv_nsec,status);
	rtc_alarm alarm;
	status=rtc_read_alarm(&alarm);
	if(!status&&efi_time_from_timespec(&alarm.time,alarm_timezone,alarm_daylight,&snapshot->alarm)){
		snapshot->alarm_valid=true;
		snapshot->alarm_enabled=alarm.enabled;
		snapshot->alarm_pending=alarm.pending;
	}
	mutex_unlock(&time_lock);
#endif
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
	/* The clock and what it wakes are the machine's: others may only read the time. */
	if(image->domain->private&&service!=EFI_SVC_GET_TIME)return EFI_UNSUPPORTED;
	switch(service){
		case EFI_SVC_GET_TIME:return get_time(image,args);
		case EFI_SVC_SET_TIME:return set_time(image,args);
		case EFI_SVC_GET_WAKEUP_TIME:return get_wakeup_time(image,args);
		case EFI_SVC_SET_WAKEUP_TIME:return set_wakeup_time(image,args);
		default:return EFI_UNSUPPORTED;
	}
}

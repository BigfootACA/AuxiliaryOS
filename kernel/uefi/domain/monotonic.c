/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/time/timer.h>

static const efi_guid monotonic_guid={
	0xeb704011,0x1402,0x11d3,{0x8e,0x77,0x00,0xa0,0xc9,0x69,0x72,0x3b}
};
static const char16 monotonic_name[]=L"MTC";
static uint32_t boot_epoch;

static uint32_t monotonic_boot_epoch(void){
	uint32_t value=__atomic_load_n(&boot_epoch,__ATOMIC_ACQUIRE);
	if(!value){
		uint64_t now=timer_read_milliseconds();
		value=(uint32_t)(now^(now>>32));
		if(!value)value=1;
		uint32_t expected=0;
		if(!__atomic_compare_exchange_n(&boot_epoch,&expected,value,false,__ATOMIC_RELEASE,__ATOMIC_ACQUIRE))
			value=expected;
	}
	return value;
}

static efi_status monotonic_store(efi_domain*domain,uint32_t value){
	return efi_variable_set(domain,monotonic_name,&monotonic_guid,
		EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,
		sizeof(value),&value);
}

efi_status efi_domain_monotonic_init(efi_domain*domain){
	uint32_t value=0,attributes=0;
	uint32_t boot_count;
	uintn_t size=sizeof(value);
	efi_status status;
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->monotonic_started){
		mutex_unlock(&domain->lock);
		return EFI_SUCCESS;
	}
	domain->monotonic_count=(uint64_t)monotonic_boot_epoch()<<32;
	domain->monotonic_exhausted=false;
	domain->monotonic_persistent=false;
	boot_count=(uint32_t)(domain->monotonic_count>>32);
	mutex_unlock(&domain->lock);
	status=efi_variable_get(domain,monotonic_name,&monotonic_guid,&attributes,&size,&value);
	if(status==EFI_NOT_FOUND){
		value=boot_count;
		attributes=EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
	}else if(status!=EFI_SUCCESS||size!=sizeof(value))return status;
	if(status==EFI_SUCCESS||value){
		if(value==UINT32_MAX)return EFI_DEVICE_ERROR;
		value++;
		status=efi_variable_set(domain,monotonic_name,&monotonic_guid,attributes,sizeof(value),&value);
		if(status!=EFI_SUCCESS&&status!=EFI_UNSUPPORTED)return status;
	}
	mutex_lock_uninterruptible(&domain->lock);
	if(!domain->monotonic_started&&status==EFI_SUCCESS){
		domain->monotonic_count=(uint64_t)value<<32;
		domain->monotonic_persistent=true;
	}
	domain->monotonic_started=true;
	mutex_unlock(&domain->lock);
	return EFI_SUCCESS;
}

static efi_status monotonic_next_locked(efi_domain*domain,uint64_t*value){
	if(domain->state!=EFI_DOMAIN_LIVE)return EFI_ABORTED;
	if(domain->runtime_phase!=EFI_DOMAIN_BOOT_SERVICES)return EFI_UNSUPPORTED;
	if(domain->monotonic_exhausted)return EFI_DEVICE_ERROR;
	*value=domain->monotonic_count;
	if(domain->monotonic_count==UINT64_MAX)domain->monotonic_exhausted=true;
	else domain->monotonic_count++;
	domain->monotonic_started=true;
	return EFI_SUCCESS;
}

efi_status efi_domain_monotonic_next(efi_domain*domain,uint64_t*value){
	efi_status status;
	if(!domain||!value)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	status=monotonic_next_locked(domain,value);
	if(status==EFI_SUCCESS&&domain->monotonic_persistent&&!(uint32_t)*value&&
		monotonic_store(domain,(uint32_t)(*value>>32))!=EFI_SUCCESS)status=EFI_DEVICE_ERROR;
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_monotonic_next_high(efi_domain*domain,uint32_t*value){
	efi_status status;
	if(!domain||!value)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE)status=EFI_ABORTED;
	else if(domain->runtime_phase!=EFI_DOMAIN_BOOT_SERVICES)status=EFI_UNSUPPORTED;
	else if(domain->monotonic_exhausted||((uint32_t)(domain->monotonic_count>>32)==UINT32_MAX))status=EFI_DEVICE_ERROR;
	else{
		uint32_t high=(uint32_t)(domain->monotonic_count>>32)+1;
		domain->monotonic_count=(uint64_t)high<<32;
		domain->monotonic_started=true;
		*value=high;
		status=EFI_SUCCESS;
		if(domain->monotonic_persistent&&monotonic_store(domain,*value)!=EFI_SUCCESS)
			status=EFI_DEVICE_ERROR;
	}
	mutex_unlock(&domain->lock);
	return status;
}

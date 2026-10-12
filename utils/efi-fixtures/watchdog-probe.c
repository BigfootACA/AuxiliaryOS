/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

typedef enum watchdog_probe_kind{
	WATCHDOG_PROBE_EXPIRE,
	WATCHDOG_PROBE_CANCEL,
	WATCHDOG_PROBE_BAD_DATA,
}watchdog_probe_kind;

#ifndef EFI_WATCHDOG_PROBE_KIND
#define EFI_WATCHDOG_PROBE_KIND WATCHDOG_PROBE_EXPIRE
#endif

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_INVALID_PARAMETER;
	efi_boot_services*boot=system->boot_services;
	if(boot->set_watchdog_timer(0,0,0,NULL)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(boot->set_watchdog_timer(1,UINT16_MAX,0,NULL)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	char16 payload[]=L"native-watchdog";
	if(boot->set_watchdog_timer(1,UINT64_C(0x10001),sizeof(payload),payload)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	payload[0]=L'X';
	if(EFI_WATCHDOG_PROBE_KIND==WATCHDOG_PROBE_CANCEL){
		if(boot->set_watchdog_timer(0,0,UINTPTR_MAX,(char16*)UINTPTR_MAX)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
		boot->stall(1100000);
		return system->con_stdout->output_string(system->con_stdout,L"EFI watchdog cancellation probe passed\r\n");
	}
	if(EFI_WATCHDOG_PROBE_KIND==WATCHDOG_PROBE_BAD_DATA){
		if(boot->set_watchdog_timer(1,UINT64_C(0x10002),sizeof(char16),(char16*)UINTPTR_MAX)!=EFI_INVALID_PARAMETER)
			return EFI_DEVICE_ERROR;
	}
	/* No further service calls: expiration must preempt a real native loop. */
	for(;;)__asm__ volatile("nop":::"memory");
}

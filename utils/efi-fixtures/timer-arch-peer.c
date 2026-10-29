/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"timer-arch-contract.h"

static const efi_guid driver_guid=EFI_TIMER_DRIVER_GUID;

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
	(void)image;
	timer_fixture_control*control=NULL;
	if(system->boot_services->locate_proto(&driver_guid,NULL,(void**)&control)!=EFI_SUCCESS||!control)return EFI_NOT_FOUND;
	efi_status status=system->boot_services->unload_image(control->image);
	control->pin_status=status;
	control->release=1;
	if(status!=EFI_ACCESS_DENIED)return EFI_COMPROMISED_DATA;
	return system->con_stdout->output_string(system->con_stdout,L"EFI Timer producer pin rejected a valid peer unload\r\n");
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"../domain/watchdog.h"

efi_status efi_service_watchdog(efi_execution*image,const uint64_t*arguments){
	if(!image||!image->domain||!arguments)return EFI_INVALID_PARAMETER;
	uint64_t timeout=arguments[0],code=arguments[1],size=arguments[2],address=arguments[3];
	/* Disable does not inspect ignored diagnostic arguments or allocate any
	 * timer, task or payload. Linux/Windows use the all-zero form. */
	if(!timeout)return efi_watchdog_set(image->domain,0,0,NULL,0);
	if(code<=UINT16_MAX)return EFI_INVALID_PARAMETER;
	if(size>EFI_WATCHDOG_DATA_LIMIT)return EFI_OUT_OF_RESOURCES;
	void*data=NULL;
	if(size){
		if(!address||address>UINTN_MAX||size>UINTN_MAX-address)return EFI_INVALID_PARAMETER;
		if(!(data=malloc((size_t)size)))return EFI_OUT_OF_RESOURCES;
		if(mm_copy_from_user(image->domain->mm,data,(uintn_t)address,(size_t)size)){
			free(data);
			return EFI_INVALID_PARAMETER;
		}
	}
	efi_status status=efi_watchdog_set(image->domain,timeout,code,data,(size_t)size);
	free(data);
	return status;
}

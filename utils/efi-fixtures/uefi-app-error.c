/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

void*memcpy(void*dest,const void*src,size_t size){(void)dest;(void)src;(void)size;return dest;}
void*memset(void*dest,int value,size_t size){(void)dest;(void)value;(void)size;return dest;}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;(void)system;
	return EFI_OUT_OF_RESOURCES;
}

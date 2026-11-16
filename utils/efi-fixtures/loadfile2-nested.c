/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

extern const uint8_t _binary_loadfile2_initrd_probe_efi_start[];
extern const uint8_t _binary_loadfile2_initrd_probe_efi_end[];

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!system||!system->boot_services)return EFI_LOAD_ERROR;
	efi_boot_services*boot=system->boot_services;
	efi_handle child=NULL;
	efi_status status=boot->load_image(false,image,NULL,
		(void*)_binary_loadfile2_initrd_probe_efi_start,
		_binary_loadfile2_initrd_probe_efi_end-_binary_loadfile2_initrd_probe_efi_start,
		&child);
	if(status!=EFI_SUCCESS)return status;
	return boot->start_image(child,NULL,NULL);
}

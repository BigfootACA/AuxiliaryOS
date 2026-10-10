/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"

efi_status efi_console_register_key(efi_console_device*device,const uint64_t*args){
	return efi_key_notifications_register(&device->notifications,args);
}

efi_status efi_console_unregister_key(efi_console_device*device,uintn_t handle){
	return efi_key_notifications_unregister(&device->notifications,handle);
}

void efi_console_notify_key(efi_console_device*device,const efi_key_data*key){
	if(efi_key_notifications_emit(&device->notifications,key)!=EFI_SUCCESS)
		__atomic_store_n(&device->input_error,true,__ATOMIC_RELEASE);
}

void efi_console_notifications_clear(efi_console_device*device){
	efi_key_notifications_clear(&device->notifications);
}

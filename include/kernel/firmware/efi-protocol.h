/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_EFI_PROTOCOL_H
#define KERNEL_FIRMWARE_EFI_PROTOCOL_H

#include<kernel/firmware/efi-domain.h>

#define EFI_PROTOCOL_LIMIT 256U

extern efi_status efi_protocol_install(efi_domain*domain,uintn_t*handle,const efi_guid*guid,uintn_t interface,bool create);
extern efi_status efi_protocol_lookup(efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t*interface);
extern efi_status efi_protocol_modify(efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t old,uintn_t replacement,bool remove);
extern void efi_protocol_remove_handle(efi_domain*domain,uintn_t handle);
extern efi_status efi_protocol_first(efi_domain*domain,const efi_guid*guid,uintn_t*interface);
extern size_t efi_protocol_handles(efi_domain*domain,const efi_guid*guid,uintn_t*handles,size_t capacity);
extern efi_status efi_protocol_register_notify(efi_domain*domain,const efi_guid*guid,uintn_t event,uintn_t*registration);
extern efi_status efi_protocol_unregister_notify(efi_domain*domain,uintn_t registration);
/* Internal kernel emitter; successful output commits the notification cursor. */
typedef efi_status(*efi_protocol_notify_emit)(uintn_t handle,uintn_t interface,void*context);
extern efi_status efi_protocol_notify_read(
	efi_domain*domain,uintn_t registration,const efi_guid*guid,efi_protocol_notify_emit emit,void*context
);

#endif

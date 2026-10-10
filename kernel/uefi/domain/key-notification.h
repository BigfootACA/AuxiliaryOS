/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_KEY_NOTIFICATION_H
#define KERNEL_UEFI_KEY_NOTIFICATION_H

#include<efi/protocols/simple_text_input_ex.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/task/sync.h>
#include<list.h>

struct efi_image_record;

typedef struct efi_key_notifications{
	efi_domain*domain;
	mutex lock;
	list*records;
	unsigned count;
}efi_key_notifications;

extern void efi_key_notifications_init(efi_key_notifications*notifications,efi_domain*domain);
extern efi_status efi_key_notifications_register(efi_key_notifications*notifications,const uint64_t*args);
extern efi_status efi_key_notifications_unregister(efi_key_notifications*notifications,uintn_t handle);
extern efi_status efi_key_notifications_emit(efi_key_notifications*notifications,const efi_key_data*key);
extern void efi_key_notifications_remove_image(efi_key_notifications*notifications,struct efi_image_record*image);
extern void efi_key_notifications_clear(efi_key_notifications*notifications);

#endif

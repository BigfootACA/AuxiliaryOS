/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_IMAGE_PRIVATE_H
#define KERNEL_UEFI_IMAGE_PRIVATE_H

#include"../domain/domain-private.h"
#include<kernel/task/pe-load.h>

#define EFI_IMAGE_LIMIT 512U
#define EFI_IMAGE_CALL_DEPTH 8U
#define EFI_IMAGE_STACK_PAGES 32U

typedef enum efi_image_state{
	EFI_IMAGE_LOADED,
	EFI_IMAGE_RUNNING,
	EFI_IMAGE_RESIDENT,
	EFI_IMAGE_UNLOADING,
	EFI_IMAGE_DEAD,
}efi_image_state;

/* The registry owns one reference; active execution/upcalls own additional pins. */
typedef struct efi_image_record{
	list node;
	efi_domain*domain;
	unsigned refs;
	unsigned calls;
	efi_image_state state;
	pe_subsystem subsystem;
	uintn_t parent;
	uintn_t device;
	size_t path_prefix;
	uintn_t allocation;
	size_t pages;
	uintn_t base;
	uintn_t entry;
	uintn_t stack;
	uintn_t metadata;
	uintn_t loaded_interface;
	uintn_t details;
	uintn_t hii_resource;
	size_t hii_size;
	size_t detail_pages;
	bool registered;
}efi_image_record;

extern efi_image_record*efi_image_ref(efi_image_record*record);
extern void efi_image_unref(efi_image_record*record);
extern efi_image_record*efi_image_find_get(efi_domain*domain,uintn_t handle);
extern efi_image_record*efi_image_code_owner_get(efi_domain*domain,uintn_t address);
extern efi_image_record*efi_image_callback_get(efi_domain*domain,uintn_t handle);
extern efi_image_record*efi_image_callback_pin(efi_image_record*record);
extern efi_image_record*efi_image_callback_pin_locked(efi_image_record*record);
extern bool efi_image_notifications_ready(const efi_image_record*record);
extern void efi_image_call_put(efi_image_record*record);
extern void efi_image_detach(efi_image_record*record);
extern void efi_image_debug_publish(efi_domain*domain,efi_image_record*record);
extern int efi_image_materialize(efi_domain*domain,const pe_reader*reader,const pe_image*pe,uintn_t parent,efi_image_record**output);
extern int efi_image_publish(efi_image_record*record,const void*path,size_t path_size,const void*options,size_t options_size);
extern int efi_image_file_read(void*context,uint64_t offset,void*buffer,size_t size);

/* Notification selection reads state while holding event_lock, not domain_lock. */
static inline void efi_image_state_set(efi_image_record*record,efi_image_state state){
	__atomic_store_n(&record->state,state,__ATOMIC_RELEASE);
}

#endif

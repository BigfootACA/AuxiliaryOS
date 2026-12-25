/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_CALL_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_CALL_PRIVATE_H

#include"provider-private.h"

typedef struct efi_provider_instance{
	list node;
	list retired_node;
	const efi_provider_ops*ops;
	void*state;
	mutex call_lock;
	wait_queue calls_wait;
	size_t calls;
	bool dirty;
	bool ready;
	bool handoff_reserved;
	bool retired;
}efi_provider_instance;

typedef enum efi_provider_callback{
	EFI_PROVIDER_CALL_INVOKE,
	EFI_PROVIDER_CALL_CONTEXT,
	EFI_PROVIDER_CALL_IMAGE_SOURCE,
	EFI_PROVIDER_CALL_FILE_PATH,
	EFI_PROVIDER_CALL_DEVICE,
	EFI_PROVIDER_CALL_HANDLE_DISK,
	EFI_PROVIDER_CALL_IMAGE_REMOVE,
	EFI_PROVIDER_CALL_FOREGROUND,
}efi_provider_callback;

extern efi_provider_instance*efi_provider_call_get(efi_domain*domain,efi_provider_type type,efi_provider_callback callback);
extern void efi_provider_call_put(efi_domain*domain,efi_provider_instance*instance);
extern void efi_provider_call_drop(efi_domain*domain,efi_provider_instance*instance,bool background);
extern void efi_provider_call_finished(efi_domain*domain,efi_provider_instance*instance);
extern void efi_provider_call_finished_locked(
	efi_domain*domain,efi_provider_instance*instance,list**destroyed
);
extern void efi_provider_destroy_list(efi_domain*domain,list*destroyed);
extern efi_provider_instance*efi_provider_stub_call_get(
	efi_domain*domain,uintn_t function,efi_provider_type*type,unsigned*method,bool*background
);
extern void efi_provider_stub_call_put(efi_domain*domain,efi_provider_instance*instance,bool background);

#endif

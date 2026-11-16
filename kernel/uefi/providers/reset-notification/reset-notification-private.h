/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_RESET_NOTIFICATION_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_RESET_NOTIFICATION_PRIVATE_H

#include "../provider-private.h"
#include <efi/protocols/reset_notification.h>

typedef enum efi_reset_notification_method {
	EFI_RESET_NOTIFICATION_REGISTER,
	EFI_RESET_NOTIFICATION_UNREGISTER,
	EFI_RESET_NOTIFICATION_METHOD_COUNT,
} efi_reset_notification_method;

typedef struct efi_reset_notification_callback {
	list node;
	uintn_t function;
	struct efi_image_record *image;
} efi_reset_notification_callback;

typedef struct efi_reset_notification_state {
	uintn_t stubs;
	uintn_t backing;
	list *callbacks;
	bool resetting;
} efi_reset_notification_state;

struct efi_execution;
struct cpu_context;
struct task;

extern bool efi_reset_notification_begin(struct efi_execution *image, struct task *owner,
					 struct cpu_context *context, const uintn_t *args);

#endif

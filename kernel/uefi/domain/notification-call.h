/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_NOTIFICATION_CALL_H
#define KERNEL_UEFI_NOTIFICATION_CALL_H

#include<stdint.h>
#include<stddef.h>
#include<kernel/firmware/efi-domain.h>

typedef enum efi_notification_abi{
	EFI_NOTIFICATION_EVENT_CONTEXT,
	EFI_NOTIFICATION_SINGLE_ARGUMENT,
	EFI_NOTIFICATION_SCALAR_ARGUMENTS,
}efi_notification_abi;

#define EFI_NOTIFICATION_ARGUMENT_MAX 8U

typedef struct efi_notification_call_ops{
	/* Optional final validation, outside EFI locks and with the executing image pinned. */
	bool(*validate)(efi_domain*domain,void*data);
	/* Invoked once, outside EFI locks, before a returned call's image pin/backing is released. */
	void(*complete)(efi_domain*domain,void*data,efi_status status);
	void(*release)(efi_domain*domain,void*data);
}efi_notification_call_ops;

typedef struct efi_notification_call{
	uintn_t arguments[EFI_NOTIFICATION_ARGUMENT_MAX];
	size_t count;
	const efi_notification_call_ops*ops;
	void*data;
}efi_notification_call;

struct efi_image_record;

/* Caller owns domain/image references and serializes queue against cookie cancellation. */
/* Image pins the logical registered/callable context; function may use any executable allocation in this Runtime. */
/* Caller keeps separately allocated callback code live while calls are queued/running; cancellation does not drain a running call. */
/* Payload is a kernel snapshot of at most one page; zero length passes a NULL argument. */
/* Each call owns one event/backing page, without coalescing or synchronous guest execution. */
/* Nonzero creator must be a caller-pinned LIVE execution identity, never a retained raw execution pointer. */
/* Execution release reassigns already-queued calls to its orphan dispatcher through the ordinary event lifecycle. */
extern efi_status efi_notification_call_queue(
	efi_domain*domain,struct efi_image_record*image,uintn_t creator,uintn_t function,efi_tpl tpl,
	uintn_t cookie,const void*payload,size_t length
);
/* A running call keeps its copied payload and logical image pin until completion/unwind. */
extern void efi_notification_call_cancel(efi_domain*domain,uintn_t cookie);
/* Successful enqueue transfers one data reference; errors leave ownership with the caller. */
/* Cancellation, unload and fault complete with EFI_ABORTED; running calls drain through their event pin. */
extern efi_status efi_notification_call_queue_scalars(
	efi_domain*domain,struct efi_image_record*image,uintn_t creator,uintn_t function,efi_tpl tpl,
	uintn_t cookie,const efi_notification_call*call
);

#endif

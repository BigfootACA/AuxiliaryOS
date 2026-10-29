/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_EVENT_PRIVATE_H
#define KERNEL_UEFI_EVENT_PRIVATE_H

#include"domain-private.h"

typedef struct efi_event_notification{
	efi_domain_event*event;
	uintn_t handle;
	uintn_t function;
	uintn_t context;
	efi_notification_abi abi;
	uintn_t arguments[EFI_NOTIFICATION_ARGUMENT_MAX];
	size_t argument_count;
	uintn_t argument;
	size_t argument_size;
	efi_tpl tpl;
	uintn_t image;
	struct efi_image_record*image_record;
}efi_event_notification;

typedef struct efi_event_wait_cursor{
	size_t cursor;
	size_t index;
	uintn_t notified;
	uint64_t completed;
}efi_event_wait_cursor;

extern efi_domain_event*efi_event_find_locked(efi_domain*domain,uintn_t handle);
extern bool efi_event_live(efi_domain*domain);
extern void efi_event_release(efi_domain*domain,efi_domain_event*event);
extern efi_status efi_event_pin(efi_domain*domain,uintn_t handle,efi_domain_event**event);
extern efi_status efi_event_signal_pin(efi_domain*domain,efi_domain_event*event);
/* Runs under event_lock: predicate must only inspect preallocated/atomic state, never block or reenter EFI. */
extern efi_status efi_event_set_readiness(efi_domain*domain,uintn_t handle,efi_event_readiness readiness,void*context);
extern void efi_event_update_readiness_locked(efi_domain_event*event);
extern bool efi_event_now(uint64_t*now);
extern bool efi_event_timer_due_locked(efi_domain*domain,efi_domain_event*event,uint64_t now);
extern void efi_event_notify_locked(efi_domain*domain,efi_domain_event*event);
extern void efi_event_signal_locked(efi_domain*domain,efi_domain_event*event);
extern void efi_events_signal_group(efi_domain*domain,const efi_guid*group);
extern void efi_event_pump_locked(efi_domain*domain,uint64_t now);
extern bool efi_event_dispatch_ready_locked(efi_domain*domain,uintn_t owner);
extern bool efi_event_dispatch_ready_enabled_locked(efi_domain*domain,uintn_t owner,bool irq_enabled);
extern bool efi_event_take(efi_domain*domain,uintn_t owner,efi_event_notification*notification);
extern bool efi_event_take_enabled(efi_domain*domain,uintn_t owner,efi_event_notification*notification,bool irq_enabled);
extern void efi_event_complete(efi_domain*domain,efi_domain_event*event);
extern void efi_event_complete_status(efi_domain*domain,efi_domain_event*event,efi_status status);
extern void efi_event_dispatch_idle(efi_domain*domain,uintn_t owner);
extern void efi_event_tpl_change(efi_domain*domain,efi_tpl old,efi_tpl next);
extern void efi_event_creator(efi_domain*domain,uintn_t handle,uintn_t owner);
extern void efi_event_image(efi_domain*domain,uintn_t handle,struct efi_image_record*image);
extern void efi_events_reassign_owner(efi_domain*domain,uintn_t old,uintn_t next);
extern void efi_events_remove_image(efi_domain*domain,uintn_t image);
extern void efi_events_remove_owner(efi_domain*domain,uintn_t owner);
extern efi_status efi_event_create_ex(
	efi_domain*domain,uint32_t type,efi_tpl tpl,uintn_t notify,uintn_t context,const efi_guid*group,uintn_t*handle
);
extern efi_status efi_event_check_call(efi_domain*domain,uintn_t handle,uintn_t owner,efi_event_wait_cursor*cursor);
extern bool efi_event_check_pending(efi_domain*domain,efi_event_wait_cursor*cursor);
extern efi_status efi_event_check_finish(efi_domain*domain,uintn_t handle);
extern efi_status efi_event_wait_continue(
	efi_domain*domain,const uintn_t*handles,size_t count,uintn_t owner,efi_event_wait_cursor*cursor
);
extern bool efi_event_orphans_locked(efi_domain*domain);
extern efi_status efi_event_dispatch_wait(efi_domain*domain,uintn_t owner);

#endif

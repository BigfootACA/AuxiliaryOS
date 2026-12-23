/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROTOCOL_PRIVATE_H
#define KERNEL_UEFI_PROTOCOL_PRIVATE_H

#include"../domain/domain-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/firmware/efi-path.h>
#include<kernel/mm/page.h>

typedef enum efi_protocol_open_mode{
	EFI_PROTOCOL_OPEN_HANDLE=EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL,
	EFI_PROTOCOL_OPEN_GET=EFI_OPEN_PROTOCOL_GET_PROTOCOL,
	EFI_PROTOCOL_OPEN_TEST=EFI_OPEN_PROTOCOL_TEST_PROTOCOL,
	EFI_PROTOCOL_OPEN_CHILD=EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,
	EFI_PROTOCOL_OPEN_DRIVER=EFI_OPEN_PROTOCOL_BY_DRIVER,
	EFI_PROTOCOL_OPEN_EXCLUSIVE=EFI_OPEN_PROTOCOL_EXCLUSIVE,
	EFI_PROTOCOL_OPEN_DRIVER_EXCLUSIVE=EFI_OPEN_PROTOCOL_BY_DRIVER|EFI_OPEN_PROTOCOL_EXCLUSIVE,
}efi_protocol_open_mode;

typedef struct efi_protocol_open_entry{
	list node;
	efi_open_proto_info info;
}efi_protocol_open_entry;

typedef struct efi_protocol_entry{
	list node;
	list bucket_node;
	uintn_t handle;
	efi_guid guid;
	uintn_t interface;
	uint64_t sequence;
	uint64_t handle_sequence;
	bool owned_handle;
	list*opens;
	void*path;
	size_t path_size;
}efi_protocol_entry;

typedef struct efi_protocol_retired_guard{
	list node;
	uintn_t address;
	size_t pages;
}efi_protocol_retired_guard;

typedef struct efi_protocol_retired_range{
	list node;
	uintn_t address;
	size_t pages;
	list*guards;
	bool deferred;
	bool releasing;
}efi_protocol_retired_range;

typedef struct efi_protocol_pending_remove{
	list node;
	uintn_t handle;
}efi_protocol_pending_remove;

static_assert(sizeof(efi_open_proto_info)==2*sizeof(efi_handle)+2*sizeof(uint32_t),"UEFI open information ABI");

extern bool efi_protocol_live(efi_domain*domain);
extern bool efi_protocol_has_handle_locked(efi_domain*domain,uintn_t handle);
extern void efi_protocol_touch_handle_locked(efi_domain*domain,uintn_t handle,uint64_t sequence);
extern efi_protocol_entry*efi_protocol_find_locked(efi_domain*domain,uintn_t handle,const efi_guid*guid);
/* Every entry on domain->protocols is also on its handle's bucket. */
extern void efi_protocol_link_locked(efi_domain*domain,efi_protocol_entry*entry);
extern void efi_protocol_unlink_locked(efi_domain*domain,efi_protocol_entry*entry);
extern efi_status efi_protocol_entry_new(efi_domain*domain,const efi_protocol_binding*pair,efi_protocol_entry**entry);
extern void efi_protocol_entry_free(efi_protocol_entry*entry);
extern bool efi_protocol_backing_alias_locked(
	efi_domain*domain,uintn_t backing,size_t pages,
	efi_protocol_entry*const*ignored,size_t ignored_count
);
extern bool efi_protocol_interface_retiring_locked(efi_domain*domain,uintn_t interface);
extern efi_status efi_protocol_retire_locked(
	efi_domain*domain,efi_protocol_retired_range*range,uintn_t address,size_t pages
);
/* Free an owned range with a node allocated beforehand; always consumes the node. */
extern efi_status efi_protocol_free_owned_node(
	efi_domain*domain,uintn_t address,size_t pages,efi_protocol_retired_range*allocated
);
extern void efi_protocol_signal_locked(efi_domain*domain,const efi_guid*guid);
extern void efi_protocol_open_clear_locked(efi_domain*domain,efi_protocol_entry*entry);
extern bool efi_protocol_open_busy_locked(efi_protocol_entry*entry);
extern void efi_protocol_drop_opens_locked(efi_domain*domain,uintn_t handle);
extern void efi_protocol_observers_notify(efi_domain*domain,const efi_guid*guid);
extern void efi_protocol_release_deferred(efi_domain*domain);
extern void efi_protocol_test_fail_next_uninstall_allocation(efi_domain*domain);

#endif

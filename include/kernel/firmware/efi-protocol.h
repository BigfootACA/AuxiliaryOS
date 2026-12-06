/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_EFI_PROTOCOL_H
#define KERNEL_FIRMWARE_EFI_PROTOCOL_H

#include<kernel/firmware/efi-domain.h>
#include<efi/boot_services.h>
#include<kernel/core/initdata.h>

#define EFI_PROTOCOL_LIMIT 2048U
#define EFI_PROTOCOL_OPEN_LIMIT 1024U
#define EFI_PROTOCOL_PATH_LIMIT (8U*1024U*1024U)

typedef struct efi_protocol_binding{
	efi_guid guid;
	uintn_t interface;
}efi_protocol_binding;

typedef struct efi_protocol_view{
	uintn_t handle;
	uintn_t interface;
	uint64_t sequence;
}efi_protocol_view;

/* Observers run without registry locks and only schedule work; NULL means handles were removed. */
typedef void(*efi_protocol_observer)(efi_domain*domain,const efi_guid*guid);
#define REGISTER_EFI_PROTOCOL_OBSERVER(_name,_callback) \
	INITDATA(efi_protocol_observer_##_name,INITDATA_EFI_PROTOCOL_OBSERVER,_callback)

extern efi_status efi_protocol_views(efi_domain*domain,const efi_guid*guid,efi_protocol_view*views,size_t capacity,size_t*count);
extern efi_status efi_protocol_view_get(efi_domain*domain,uintn_t handle,const efi_guid*guid,efi_protocol_view*view);
/* Same selection order as LocateProtocol, with identity captured atomically. */
extern efi_status efi_protocol_view_first(efi_domain*domain,const efi_guid*guid,efi_protocol_view*view);
typedef enum efi_controller_relation{
	EFI_CONTROLLER_DRIVERS,
	EFI_CONTROLLER_CHILDREN,
}efi_controller_relation;

extern bool efi_protocol_handle_valid(efi_domain*domain,uintn_t handle);
/* Capture one installed protocol as a stable handle identity anchor. */
extern efi_status efi_protocol_handle_identity_get(
	efi_domain*domain,uintn_t handle,efi_guid*guid,efi_protocol_view*view
);
/* Unique snapshots; short buffers return the required count without partial output. */
extern efi_status efi_protocol_controller_handles(
	efi_domain*domain,uintn_t controller,uintn_t agent,efi_controller_relation relation,
	uintn_t*handles,size_t capacity,size_t*count
);
extern efi_status efi_protocol_exclusive_drivers(
	efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t*drivers,size_t capacity,size_t*count
);
extern efi_status efi_protocol_mutation_drivers(
	efi_domain*domain,uintn_t handle,const efi_protocol_binding*pairs,size_t count,
	uintn_t*drivers,size_t capacity,size_t*driver_count
);
extern uint64_t efi_protocol_sequence_get(efi_domain*domain);
extern size_t efi_protocol_handles_after(efi_domain*domain,uint64_t sequence,uintn_t*handles,size_t capacity);

/* Emitters only copy kernel buffers; never invoke EFI or allocate domain memory. */
typedef efi_status(*efi_protocol_interface_emit)(uintn_t interface,void*context);
typedef efi_status(*efi_protocol_handle_emit)(uintn_t handle,void*context);

extern efi_status efi_protocol_install(efi_domain*domain,uintn_t*handle,const efi_guid*guid,uintn_t interface,bool create);
extern efi_status efi_protocol_lookup(efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t*interface);
extern efi_status efi_protocol_modify(efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t old,uintn_t replacement,bool remove);
extern efi_status efi_protocol_remove_handle(efi_domain*domain,uintn_t handle);
extern void efi_protocol_queue_remove_handle(efi_domain*domain,uintn_t handle);
extern efi_status efi_protocol_free_owned_guarded(efi_domain*domain,uintn_t address,size_t pages);
extern efi_status efi_protocol_defer_owned_free(
	efi_domain*domain,uintn_t address,size_t pages,uintn_t guard_address,size_t guard_pages
);
extern efi_status efi_protocol_defer_owned_free_many(
	efi_domain*domain,uintn_t address,size_t pages,const uintn_t*guards,size_t guard_count
);
extern efi_status efi_protocol_remove_binding(efi_domain *domain, uintn_t handle,
					const efi_protocol_binding *pair);
extern efi_status efi_protocol_remove_binding_guarded(
	efi_domain *domain, uintn_t handle, const efi_protocol_binding *pair,
	uintn_t backing, size_t pages
);
extern efi_status efi_protocol_first(efi_domain*domain,const efi_guid*guid,uintn_t*interface);
/* A GUID has at most one interface per handle; NULL counts every installed interface. */
extern size_t efi_protocol_count(efi_domain*domain,const efi_guid*guid);
extern size_t efi_protocol_handles(efi_domain*domain,const efi_guid*guid,uintn_t*handles,size_t capacity);
extern efi_status efi_protocol_register_notify(efi_domain*domain,const efi_guid*guid,uintn_t event,uintn_t*registration);
extern efi_status efi_protocol_unregister_notify(efi_domain*domain,uintn_t registration);
extern efi_status efi_protocol_open(
	efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t agent,uintn_t controller,uint32_t attributes,
	efi_protocol_interface_emit emit,void*context
);
extern efi_status efi_protocol_close(efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t agent,uintn_t controller);
extern efi_status efi_protocol_open_information(
	efi_domain*domain,uintn_t handle,const efi_guid*guid,efi_open_proto_info*entries,size_t capacity,size_t*count
);
extern efi_status efi_protocol_guids(efi_domain*domain,uintn_t handle,efi_guid*guids,size_t capacity,size_t*count);
extern efi_status efi_protocol_install_many(
	efi_domain*domain,uintn_t*handle,const efi_protocol_binding*pairs,size_t count,bool create,bool unique_path,
	efi_protocol_handle_emit emit,void*context
);
extern efi_status efi_protocol_install_many_excluding(
	efi_domain *domain, uintn_t *handle, const efi_protocol_binding *pairs,
	size_t count, bool create, bool unique_path, uintn_t excluded,
	efi_protocol_handle_emit emit, void *context
);
extern efi_status efi_protocol_uninstall_many(efi_domain*domain,uintn_t handle,const efi_protocol_binding*pairs,size_t count);
extern efi_status efi_protocol_uninstall_many_guarded(
	efi_domain*domain,uintn_t handle,const efi_protocol_binding*pairs,size_t count,
	uintn_t backing,size_t pages
);
/* Publish a service child and its parent BY_CHILD open atomically. The emit
 * callback only copies the final handle and must not reenter protocol APIs. */
extern efi_status efi_protocol_install_child(
	efi_domain*domain,uintn_t parent,const efi_guid*parent_guid,uintn_t agent,
	uintn_t*child,const efi_guid*child_guid,uintn_t interface,efi_protocol_handle_emit emit,void*context
);
extern efi_status efi_protocol_locate_path(
	efi_domain*domain,const efi_guid*guid,const void*path,size_t size,uintn_t*handle,size_t*matched
);
extern efi_status efi_protocol_locate_path_excluding(
	efi_domain*domain,const efi_guid*guid,const void*path,size_t size,uintn_t excluded,uintn_t*handle,size_t*matched
);
extern efi_status efi_protocol_read_path(efi_domain*domain,uintn_t address,void**path,size_t*size);
/* Internal kernel emitter; successful output commits the notification cursor. */
typedef efi_status(*efi_protocol_notify_emit)(uintn_t handle,uintn_t interface,void*context);
extern efi_status efi_protocol_notify_read(
	efi_domain*domain,uintn_t registration,const efi_guid*guid,efi_protocol_notify_emit emit,void*context
);

#endif

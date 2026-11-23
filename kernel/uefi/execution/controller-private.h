/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_CONTROLLER_PRIVATE_H
#define KERNEL_UEFI_CONTROLLER_PRIVATE_H

#include"execution-private.h"
#include<efi/protocols/driver_binding.h>
#include<efi/protocols/driver_override.h>
#include"../domain/controller-transaction.h"

typedef enum efi_driver_precedence{
	EFI_DRIVER_CONTEXT,
	EFI_DRIVER_PLATFORM,
	EFI_DRIVER_FAMILY,
	EFI_DRIVER_BUS,
	EFI_DRIVER_BINDING,
}efi_driver_precedence;

typedef enum efi_override_phase{
	EFI_OVERRIDE_BEGIN,
	EFI_OVERRIDE_PLATFORM_RETURN,
	EFI_OVERRIDE_FAMILY_NEXT,
	EFI_OVERRIDE_FAMILY_RETURN,
	EFI_OVERRIDE_BUS_BEGIN,
	EFI_OVERRIDE_BUS_RETURN,
	EFI_OVERRIDE_DONE,
}efi_override_phase;

typedef enum efi_controller_request{
	EFI_CONTROLLER_CONNECT,
	EFI_CONTROLLER_DISCONNECT,
	EFI_CONTROLLER_EXCLUSIVE,
}efi_controller_request;

typedef enum efi_controller_phase{
	EFI_CONTROLLER_SELECT,
	EFI_CONTROLLER_SUPPORTED_RETURN,
	EFI_CONTROLLER_START_RETURN,
	EFI_CONTROLLER_CHILD_STOP_RETURN,
	EFI_CONTROLLER_STOP_RETURN,
}efi_controller_phase;

typedef struct efi_binding_candidate{
	uintn_t handle;
	uintn_t interface;
	uint64_t sequence;
	efi_driver_binding_protocol binding;
	efi_image_record*record;
	efi_driver_precedence precedence;
	size_t priority;
	uint32_t family_version;
	bool consumed;
}efi_binding_candidate;

typedef struct efi_controller_job{
	uintn_t controller;
	efi_guid controller_guid;
	efi_protocol_view controller_identity;
	uintn_t driver;
	uintn_t child;
	bool root;
}efi_controller_job;

typedef struct efi_controller_operation{
	efi_domain*domain;
	uintn_t actor;
	efi_controller_transaction transactions[EFI_PROTOCOL_LIMIT];
	size_t transaction_count;
	efi_controller_request request;
	efi_controller_phase phase;
	efi_controller_job jobs[EFI_PROTOCOL_LIMIT];
	size_t job_count;
	size_t job_index;
	uintn_t drivers[EFI_PROTOCOL_LIMIT];
	size_t driver_count;
	size_t driver_index;
	uintn_t children[EFI_PROTOCOL_LIMIT];
	size_t child_count;
	uintn_t context_handles[EFI_PROTOCOL_LIMIT];
	size_t context_count;
	efi_binding_candidate*candidates;
	size_t candidate_count;
	size_t candidate_index;
	efi_protocol_view*binding_views;
	size_t binding_view_count;
	unsigned binding_restarts;
	efi_override_phase override_phase;
	uintn_t override_interface;
	uintn_t override_function;
	efi_protocol_view override_view;
	size_t override_index;
	size_t override_count;
	uintn_t override_handles[EFI_PROTOCOL_LIMIT];
	uintn_t parameters;
	size_t parameter_pages;
	uintn_t remaining;
	size_t remaining_pages;
	uint64_t open_args[6];
	efi_guid open_guid;
	efi_status status;
	efi_status last;
	bool recursive;
	bool node_started;
	bool root_started;
	bool end_path;
	bool initialized;
	bool done;
	const efi_guest_call_ops*completion;
	void*completion_data;
}efi_controller_operation;

#define EFI_CONTROLLER_CHILD_BUFFER_OFFSET sizeof(efi_guid)

extern const efi_guest_call_ops efi_controller_call_ops;
extern void efi_controller_operation_free(efi_controller_operation*operation);
extern void efi_controller_candidates_clear(efi_controller_operation*operation);
extern efi_status efi_controller_candidates_load(efi_controller_operation*operation);
extern efi_status efi_controller_candidate_refresh(efi_domain*domain,efi_binding_candidate*candidate);
extern efi_status efi_controller_disconnect_jobs(efi_controller_operation*operation,uintn_t controller,uintn_t driver,uintn_t child);
extern bool efi_controller_child_buffer_fits(size_t count);
extern bool efi_controller_connect_advance(efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation);
extern bool efi_controller_disconnect_advance(efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation);
extern void efi_controller_advance(efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation);
extern efi_status efi_controller_claim_job(efi_controller_operation*operation,uintn_t controller);
extern efi_status efi_controller_override_advance(efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation,bool*pending);
extern efi_status efi_controller_job_identity_check(efi_controller_operation*operation);
extern void efi_controller_candidates_sort(efi_controller_operation*operation);
extern bool efi_controller_candidates_added(efi_controller_operation*operation);
extern void efi_controller_connect(
	efi_execution*image,task*owner,cpu_context*context,uintn_t controller,bool recursive,
	const efi_guest_call_ops*completion,void*data
);
extern void efi_controller_disconnect(
	efi_execution*image,task*owner,cpu_context*context,uintn_t controller,uintn_t driver,uintn_t child,
	const efi_guest_call_ops*completion,void*data
);

#endif

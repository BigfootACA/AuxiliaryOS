/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DISPLAY_PRIVATE_H
#define KERNEL_UEFI_DISPLAY_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include"../../domain/memory-region.h"
#include<kernel/interaction/display/display-surface.h>
#include<kernel/interaction/display/display-edid.h>
#include<kernel/interaction/display/display-handoff.h>
#include"../provider-handoff.h"
#include<efi/protocols/graphics_output.h>
#include<efi/protocols/edid.h>
#include<efi/protocols/device_path.h>

typedef enum efi_display_method{
	EFI_DISPLAY_QUERY_MODE,
	EFI_DISPLAY_SET_MODE,
	EFI_DISPLAY_BLT,
	EFI_DISPLAY_GET_EDID,
	EFI_DISPLAY_METHOD_COUNT,
}efi_display_method;

typedef struct cdecl_attr(packed) efi_display_device_path{
	efi_device_path_protocol header;
	efi_guid guid;
	uint64_t endpoint;
	uint64_t bus_address;
	uint64_t bus_length;
	char physical_path[DISPLAY_RECORD_PATH_MAX];
	char bus_path[DISPLAY_RECORD_PATH_MAX];
}efi_display_device_path;

typedef struct efi_display_backing{
	efi_graphics_output_protocol protocol;
	efi_graphics_output_protocol_mode mode;
	efi_graphics_output_mode_information info;
	efi_edid_discovered_protocol discovered;
	efi_edid_active_protocol active;
	uint8_t path[sizeof(efi_display_device_path)+sizeof(efi_device_path_protocol)];
}efi_display_backing;

typedef struct efi_display_edid_payload{
	list node;
	uintn_t address;
	size_t pages;
}efi_display_edid_payload;

typedef struct efi_display_override_request efi_display_override_request;

typedef struct efi_display_device{
	list node;
	list*edid_payloads;
	display_record record;
	display_endpoint*endpoint;
	display_surface*surface;
	efi_memory_region*region;
	uintn_t backing;
	uintn_t handle;
	uint64_t edid_generation;
	efi_display_override_request*override_request;
	efi_protocol_view override_source;
	uintn_t override_function;
	uint64_t override_generation;
	uint8_t*guest_edid;
	size_t guest_edid_size;
	uint32_t guest_edid_policy;
	screen pixels;
	uint8_t*shadow;
	size_t size;
	size_t current;
	efi_graphics_output_mode_information info;
	mutex lock;
	bool present;
	bool edid_published;
	bool edid_initialized;
	bool edid_dirty;
	bool guest_override_valid;
	bool override_checked;
	/* The GOP buffer is the scanout itself, not a mirror the worker
	 * presents until ExitBootServices. */
	bool native_framebuffer;
	/* The framebuffer whose scanout addresses the endpoint reserved for
	 * handoff, referenced until they are given back: regions are cleared
	 * before the provider is destroyed. */
	mm_pinned_region*reserved_framebuffer;
}efi_display_device;

typedef struct efi_display_state{
	efi_domain*domain;
	list*devices;
	mutex devices_lock;
	uintn_t stubs;
	uintn_t override_backing;
	uintn_t override_handle;
	/* The override change count at which no EDID override protocol existed. */
	uint64_t override_absent;
	bool override_absent_valid;
	uint64_t generation;
	spinlock worker_lock;
	wait_queue worker_wait;
	task*worker;
	bool worker_present;
	bool stop;
}efi_display_state;

extern uint64_t efi_display_busy_deadline(void);
extern bool efi_display_busy_retry(int r,uint64_t deadline);
extern int efi_display_publish(efi_display_state*state,const display_record*record,efi_display_device**out);
extern efi_status efi_display_initialize(efi_display_state*state,efi_display_device*device);
extern void efi_display_mirror(efi_display_device*device);
extern int efi_display_quiesce_device(efi_display_device*device);
extern void efi_display_destroy_device(efi_display_state*state,efi_display_device*device);
extern efi_status efi_display_mode(efi_display_state*state,efi_display_device*device,efi_display_method method,const uint64_t*args);
extern efi_status efi_display_blt(efi_display_state*state,efi_display_device*device,const uint64_t*args);
extern int efi_display_refresh_pixels(efi_display_device*device);
extern int efi_display_worker_start(efi_display_state*state);
extern void efi_display_worker_stop(efi_display_state*state);
extern efi_status efi_display_edid_refresh(efi_display_state*state,efi_display_device*device);
extern efi_status efi_display_edid_override(efi_display_state*state,const uint64_t*args);
extern void efi_display_edid_destroy(efi_display_state*state);
extern void efi_display_edid_device_destroy(efi_display_state*state,efi_display_device*device);
extern int efi_display_override_poll(efi_display_state*state,efi_display_device*device);
extern void efi_display_override_cancel(efi_display_state*state,efi_display_device*device);
extern void efi_display_override_changed(void);
extern const efi_provider_handoff_ops efi_display_handoff_ops;

#endif

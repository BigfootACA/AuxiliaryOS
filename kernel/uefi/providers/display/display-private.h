/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DISPLAY_PRIVATE_H
#define KERNEL_UEFI_DISPLAY_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include"../../domain/memory-region.h"
#include<kernel/interaction/display/display-surface.h>
#include<efi/protocols/graphics_output.h>
#include<efi/protocols/device_path.h>

typedef enum efi_display_method{
	EFI_DISPLAY_QUERY_MODE,
	EFI_DISPLAY_SET_MODE,
	EFI_DISPLAY_BLT,
	EFI_DISPLAY_METHOD_COUNT,
}efi_display_method;

typedef struct efi_display_backing{
	efi_graphics_output_protocol protocol;
	efi_graphics_output_protocol_mode mode;
	efi_graphics_output_mode_information info;
	uint8_t path[40];
}efi_display_backing;

typedef struct efi_display_device{
	list node;
	display_record record;
	display_endpoint*endpoint;
	display_surface*surface;
	efi_memory_region*region;
	uintn_t backing;
	uintn_t handle;
	screen pixels;
	uint8_t*shadow;
	size_t size;
	size_t current;
	efi_graphics_output_mode_information info;
	mutex lock;
	bool present;
}efi_display_device;

typedef struct efi_display_state{
	efi_domain*domain;
	list*devices;
	mutex devices_lock;
	uintn_t stubs;
	uint64_t generation;
	spinlock worker_lock;
	wait_queue worker_wait;
	task*worker;
	bool worker_present;
	bool stop;
}efi_display_state;

extern int efi_display_publish(efi_display_state*state,const display_record*record,efi_display_device**out);
extern void efi_display_mirror(efi_display_device*device);
extern int efi_display_quiesce_device(efi_display_device*device);
extern void efi_display_destroy_device(efi_display_state*state,efi_display_device*device);
extern efi_status efi_display_mode(efi_display_state*state,efi_display_device*device,efi_display_method method,const uint64_t*args);
extern efi_status efi_display_blt(efi_display_state*state,efi_display_device*device,const uint64_t*args);
extern int efi_display_refresh_pixels(efi_display_device*device);
extern int efi_display_worker_start(efi_display_state*state);
extern void efi_display_worker_stop(efi_display_state*state);

#endif

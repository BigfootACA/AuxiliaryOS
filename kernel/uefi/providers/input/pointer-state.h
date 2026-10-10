/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_INPUT_POINTER_STATE_H
#define KERNEL_UEFI_INPUT_POINTER_STATE_H

#include"input-private.h"

typedef enum efi_pointer_axis{
	EFI_POINTER_X,
	EFI_POINTER_Y,
	EFI_POINTER_Z,
	EFI_POINTER_AXIS_COUNT,
}efi_pointer_axis;

typedef enum efi_pointer_linux_code{
	EFI_POINTER_REL_Z=0x02,
	EFI_POINTER_ABS_Z=0x02,
	EFI_POINTER_BTN_STYLUS2=0x14C,
}efi_pointer_linux_code;

typedef enum efi_pointer_nominal_resolution{
	EFI_POINTER_NOMINAL_MOUSE=8,
	EFI_POINTER_NOMINAL_WHEEL=1,
	EFI_POINTER_HIGH_RES_WHEEL=120,
}efi_pointer_nominal_resolution;

typedef struct efi_pointer_contact{
	int32_t coordinate[EFI_POINTER_AXIS_COUNT];
	unsigned slot;
	int tracking_id;
	bool primary_valid;
	bool position_valid;
	bool active;
	bool left;
	bool right;
	bool alternate;
}efi_pointer_contact;

extern bool efi_pointer_touchpad(const input_record*record);
extern unsigned efi_pointer_absolute_axis(const efi_input_device*device,efi_pointer_axis axis);
extern bool efi_pointer_axis_available(const efi_input_device*device,unsigned code);
extern uint64_t efi_pointer_normalize(const efi_input_device*device,unsigned code,int32_t value);
extern int efi_pointer_relative_axis(const efi_input_device*device,unsigned code);
extern bool efi_pointer_pressure(const efi_input_device*device);
extern void efi_pointer_contact_read(
	efi_input_device*device,const input_stream_state*sample,efi_input_interface interface,efi_pointer_contact*contact
);
extern efi_absolute_pointer_state efi_pointer_absolute_state(efi_input_device*device,const efi_pointer_contact*contact);
extern void efi_pointer_relative_rebase(efi_input_device*device,const input_stream_state*sample);
extern void efi_pointer_absolute_rebase(efi_input_device*device,const input_stream_state*sample);

#endif

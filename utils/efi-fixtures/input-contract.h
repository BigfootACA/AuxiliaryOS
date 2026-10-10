/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_INPUT_CONTRACT_H
#define EFI_FIXTURE_INPUT_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/input_device_path.h>
#include<efi/protocols/simple_text_input_ex.h>
#include<efi/protocols/simple_text_output.h>
#include<efi/protocols/simple_pointer.h>
#include<efi/protocols/absolute_pointer.h>
#include<limits.h>

#define EFI_INPUT_PROBE_TIMEOUT_US 8000000U
#define EFI_INPUT_PROBE_QUIET_US 100000U
#define EFI_INPUT_PROBE_PATH_MAX 1024U
#define EFI_INPUT_PROBE_QMP_ABSOLUTE_MAX 32767U
#define EFI_INPUT_PROBE_RESERVED_TOGGLE 0x08U
#define EFI_INPUT_PROBE_ACTIVE_TOGGLES (EFI_SCROLL_LOCK_ACTIVE|EFI_NUM_LOCK_ACTIVE|EFI_CAPS_LOCK_ACTIVE)

typedef struct input_probe_context{
	efi_system_table*system;
	efi_boot_services*boot;
	efi_handle*handles;
	efi_simple_text_input_protocol*basic;
	efi_simple_text_input_ex_protocol*extended;
	efi_simple_pointer_protocol*relative;
	efi_absolute_pointer_protocol*absolute;
	efi_simple_pointer_mode*relative_mode;
	efi_absolute_pointer_mode*absolute_mode;
	efi_simple_pointer_mode saved_relative;
	efi_absolute_pointer_mode saved_absolute;
	uint64_t keyboard_id;
	uint64_t relative_id;
	uint64_t absolute_id;
	efi_key_toggle_state saved_toggle;
	efi_key_toggle_state active_toggle;
	bool toggle_saved;
	void*notify_handle;
	void*duplicate_handle;
	efi_key_data notify_key;
	unsigned notify_calls;
	bool notify_valid;
	efi_event timer;
	const char16*phase;
	const char16*failure_phase;
	const char16*failure;
	uint64_t actual;
	uint64_t expected;
	bool failed;
}input_probe_context;

_Static_assert(sizeof(efi_input_device_path)==40,"input vendor identity ABI");
_Static_assert(sizeof(efi_simple_pointer_mode)==32,"UEFI SimplePointer Mode natural ABI");
_Static_assert(sizeof(efi_simple_pointer_state)==16,"UEFI SimplePointer State natural ABI");
_Static_assert(sizeof(efi_simple_pointer_protocol)==32,"UEFI SimplePointer protocol ABI");
_Static_assert(sizeof(efi_absolute_pointer_mode)==56,"UEFI AbsolutePointer Mode natural ABI");
_Static_assert(sizeof(efi_absolute_pointer_state)==32,"UEFI AbsolutePointer State natural ABI");
_Static_assert(sizeof(efi_absolute_pointer_protocol)==32,"UEFI AbsolutePointer protocol ABI");
_Static_assert(offsetof(efi_absolute_pointer_mode,attrs)==48,"AbsolutePointer Mode attributes ABI offset");
_Static_assert(offsetof(efi_absolute_pointer_state,active_buttons)==24,"AbsolutePointer State buttons ABI offset");

extern input_probe_context input_probe;
extern bool input_status(efi_status actual,efi_status expected);
extern bool input_number(uint64_t actual,uint64_t expected,const char16*message);
extern bool input_valid(bool condition,const char16*message);
extern bool input_checkpoint(const char16*text);
extern bool input_timestamp(uint64_t*microseconds);
extern bool input_wait(efi_event event);
extern bool input_event_quiet(efi_event event);
extern bool input_keyboard_tests(void);
extern bool input_pointer_tests(void);
extern bool input_standard_keyboard_test(void);
extern bool input_keyboard_cleanup(void);

#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_CONSOLE_CONTRACT_H
#define EFI_FIXTURE_CONSOLE_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/simple_text_input.h>
#include<efi/protocols/simple_text_input_ex.h>
#include<efi/protocols/simple_text_output.h>
#include<efi/protocols/loaded_image.h>
#include<limits.h>

#define EFI_CONSOLE_PROBE_SIGNATURE SIGNATURE_64('C','O','N','T','E','S','T','S')

_Static_assert(sizeof(efi_input_key)==4,"UEFI EFI_INPUT_KEY ABI");
_Static_assert(sizeof(efi_key_data)==12,"UEFI EFI_KEY_DATA ABI");
_Static_assert(sizeof(efi_simple_text_output_mode)==24,"UEFI output mode ABI");

typedef enum console_input_slot{
	CONSOLE_KEY_ASCII,
	CONSOLE_KEY_SCAN,
	CONSOLE_KEY_TAB,
	CONSOLE_KEY_UTF8,
	CONSOLE_KEY_RETURN,
	CONSOLE_KEY_COUNT,
}console_input_slot;

typedef struct console_probe_context{
	uint64_t signature;
	efi_system_table*system;
	efi_boot_services*boot;
	efi_handle image;
	efi_simple_text_input_protocol*input;
	efi_simple_text_input_ex_protocol*input_ex;
	efi_simple_text_output_protocol*output;
	efi_simple_text_output_mode*mode;
	uintn_t columns;
	uintn_t rows;
	void*notify_handle;
	volatile unsigned notify_calls;
	efi_key_data notify_key;
	volatile efi_tpl notify_tpl;
	volatile efi_status nested_status;
	volatile uint32_t notify_crc;
	volatile efi_status unload_status;
	const char16*phase;
	const char16*failure;
	efi_status actual;
	efi_status expected;
}console_probe_context;

extern console_probe_context console_probe;
extern bool console_status(efi_status actual,efi_status expected);
extern bool console_valid(bool condition,const char16*message);
extern bool console_output_tests(void);
extern bool console_keynotify_tests(void);

#endif

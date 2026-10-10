/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_SERIAL_CONTRACT_H
#define EFI_FIXTURE_SERIAL_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/serial_io.h>
#include<efi/protocols/simple_text_input.h>
#include<efi/protocols/simple_text_output.h>
#include<efi/protocols/uart_device_path.h>
#include<limits.h>

#define EFI_SERIAL_SHORT_TIMEOUT_US 20000U
#define EFI_SERIAL_HOST_TIMEOUT_US 1000000U
#define EFI_SERIAL_FIXTURE_LOOP_CAPACITY 4096U
#define EFI_SERIAL_CONTROL_WRITABLE (EFI_SERIAL_DATA_TERMINAL_READY|EFI_SERIAL_REQUEST_TO_SEND| \
	EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE|EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE|EFI_SERIAL_HARDWARE_FLOW_CONTROL_ENABLE)
#define EFI_SERIAL_CONTROL_LOOPBACK (EFI_SERIAL_HARDWARE_LOOPBACK_ENABLE|EFI_SERIAL_SOFTWARE_LOOPBACK_ENABLE)

typedef enum serial_path_source{
	SERIAL_PATH_TTY,
	SERIAL_PATH_STANDARD_INPUT,
	SERIAL_PATH_STANDARD_OUTPUT,
	SERIAL_PATH_STANDARD_ERROR,
}serial_path_source;

typedef struct cdecl_attr(packed) serial_console_path{
	efi_device_path_protocol header;
	efi_guid guid;
	uint64_t endpoint;
	uint64_t backend;
	uint32_t source;
}serial_console_path;

typedef struct serial_probe_context{
	efi_system_table*system;
	efi_boot_services*boot;
	efi_serial_io_protocol*serial;
	efi_simple_text_output_protocol*output;
	efi_simple_text_input_protocol*input;
	efi_serial_io_mode*mode;
	efi_serial_io_mode saved_mode;
	uint32_t saved_control;
	uint32_t safe_control;
	bool saved;
	void*loop_pool;
	const char16*phase;
	const char16*failure;
	efi_status actual;
	efi_status expected;
}serial_probe_context;

_Static_assert(sizeof(efi_serial_io_mode)==32,"UEFI serial mode ABI");

extern serial_probe_context serial_probe;
extern bool serial_status(efi_status actual,efi_status expected);
extern bool serial_valid(bool condition,const char16*message);
extern bool serial_safe_attributes(uint32_t timeout);
extern bool serial_transfer_tests(void);
extern bool serial_public_state_test(void);
extern bool serial_wait_input(bool available);
extern bool serial_timestamp(uint64_t*microseconds);
extern bool serial_elapsed(uint64_t before,uint32_t timeout);

#endif

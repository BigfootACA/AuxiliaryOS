/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_DISPATCH_CONTRACT_H
#define EFI_FIXTURE_DISPATCH_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>

#define EFI_DISPATCH_CONTRACT_SIGNATURE SIGNATURE_64('D','I','S','P','T','E','S','T')
#define EFI_DISPATCH_PROTOCOL_GUID {0x917AE481,0x34BA,0x418A,{0xBC,0x28,0x42,0x09,0x01,0x9C,0x15,0xB7}}
#define EFI_DISPATCH_PERIOD_100NS UINT64_C(100000)
#define EFI_DISPATCH_FAULT_PERIOD_100NS UINT64_C(500000)
#define EFI_DISPATCH_FAULT_CALLBACKS 8
#define EFI_DISPATCH_REQUIRED_CALLBACKS 3
#define EFI_DISPATCH_NESTED_CALLS 3

typedef enum dispatch_fixture_mode{
	DISPATCH_FIXTURE_PRODUCER,
	DISPATCH_FIXTURE_CONSUMER,
	DISPATCH_FIXTURE_FAULT_PRODUCER,
}dispatch_fixture_mode;

typedef struct dispatch_contract{
	uint64_t signature;
	efi_system_table*system;
	efi_handle image;
	efi_handle marker;
	efi_event event;
	uint64_t period_100ns;
	unsigned fault_after;
	volatile unsigned callback_calls;
	volatile unsigned callback_errors;
	volatile unsigned nested_calls;
	volatile uint32_t last_crc32;
	volatile efi_status self_unload_status;
	volatile efi_status last_status;
}dispatch_contract;

typedef struct dispatch_marker_protocol{
	uint64_t signature;
	dispatch_contract*contract;
	efi_handle image;
	efi_event event;
}dispatch_marker_protocol;

#endif

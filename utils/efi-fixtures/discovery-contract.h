/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_DISCOVERY_CONTRACT_H
#define EFI_FIXTURE_DISCOVERY_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/simple_filesystem.h>

#define EFI_DISCOVERY_CONTRACT_SIGNATURE SIGNATURE_64('D','I','S','C','T','E','S','T')
#define EFI_DISCOVERY_PROTOCOL_GUID {0x9AE346A5,0x87D1,0x4639,{0x99,0x92,0x4E,0xD7,0x81,0x2B,0x40,0x15}}
#define EFI_DISCOVERY_MARKER_NAME L"\\efi-discovery.marker"
#define EFI_DISCOVERY_MARKER_DATA "EFI-DISCOVERY-OK"
#define EFI_DISCOVERY_DEVICE_LIMIT 8U
#define EFI_DISCOVERY_CURSOR_LIMIT 256U

typedef enum discovery_state{
	DISCOVERY_WAITING,
	DISCOVERY_OBSERVED,
	DISCOVERY_CLOSED,
	DISCOVERY_ERROR,
}discovery_state;

typedef struct discovery_contract{
	uint64_t signature;
	efi_system_table*system;
	efi_handle image;
	efi_handle marker;
	efi_event notify_event;
	void*registration;
	unsigned wanted_volumes;
	volatile unsigned callback_events;
	volatile unsigned notified_handles;
	volatile unsigned ignored_volumes;
	volatile unsigned marked_events;
	volatile unsigned observed_volumes;
	volatile unsigned callback_errors;
	efi_handle seen_devices[EFI_DISCOVERY_DEVICE_LIMIT];
	efi_handle last_device;
	volatile efi_status last_status;
	volatile discovery_state state;
}discovery_contract;

typedef struct discovery_marker_protocol{
	uint64_t signature;
	discovery_contract*contract;
	efi_handle image;
	efi_event event;
}discovery_marker_protocol;

#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_INPUT_DEVICE_PATH_H
#define EFI_PROTOCOL_INPUT_DEVICE_PATH_H

#include<efi/protocols/device_path.h>

#define EFI_INPUT_DEVICE_PATH_GUID {0x261F5826,0xED8B,0x4B7D,{0x81,0x94,0xF0,0x18,0x3B,0x4C,0x9E,0x52}}

/* Stable kernel input identity, encoded as a standard vendor hardware node. */
typedef struct cdecl_attr(packed) efi_input_device_path{
	efi_device_path_protocol header;
	efi_guid guid;
	uint64_t endpoint;
	uint16_t bus;
	uint16_t vendor;
	uint16_t product;
	uint16_t version;
	uint32_t kind;
}efi_input_device_path;

_Static_assert(sizeof(efi_input_device_path)==40,"EFI input identity device path ABI");

#endif

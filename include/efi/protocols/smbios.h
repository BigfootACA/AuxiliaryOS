/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_SMBIOS_H
#define EFI_PROTOCOL_SMBIOS_H

#include <efi/efi_types.h>
#include <efi/efi_status.h>

#define EFI_SMBIOS_PROTOCOL_GUID \
	{0x03583ff6, 0xcb36, 0x4940, {0x94, 0x7e, 0xb9, 0xb3, 0x9f, 0x4a, 0xfa, 0xf7}}

#define EFI_SMBIOS_HANDLE_PI_RESERVED 0xfffeU
#define EFI_SMBIOS_TYPE_ALL 0xffU

typedef uint16_t efi_smbios_handle;
typedef uint8_t efi_smbios_type;
typedef struct efi_smbios_table_header {
	uint8_t type;
	uint8_t length;
	uint16_t handle;
} cdecl_attr_packed efi_smbios_table_header;
typedef struct efi_smbios_table_header *efi_smbios_record_ptr;

typedef struct efi_smbios_protocol efi_smbios_protocol;
typedef efi_status efiapi (*efi_smbios_add_t)(efi_smbios_protocol *, uintn_t,
	efi_smbios_handle *, efi_smbios_table_header *);
typedef efi_status efiapi (*efi_smbios_update_string_t)(efi_smbios_protocol *,
	efi_smbios_handle *, uintn_t *, char *);
typedef efi_status efiapi (*efi_smbios_remove_t)(efi_smbios_protocol *,
	efi_smbios_handle);
typedef efi_status efiapi (*efi_smbios_get_next_t)(efi_smbios_protocol *,
	efi_smbios_handle *, efi_smbios_type *, efi_smbios_record_ptr *,
	uintn_t *);

struct efi_smbios_protocol {
	efi_smbios_add_t add;
	efi_smbios_update_string_t update_string;
	efi_smbios_remove_t remove;
	efi_smbios_get_next_t get_next;
	uint8_t major_version;
	uint8_t minor_version;
};

extern const efi_guid gEfiSmbiosProtocolGuid;

static_assert(sizeof(efi_smbios_table_header) == 4, "SMBIOS record ABI");
static_assert(sizeof(efi_smbios_protocol) ==
	((4 * sizeof(void *) + 2 + sizeof(void *) - 1) & ~(sizeof(void *) - 1)),
	"SMBIOS protocol ABI");

#endif

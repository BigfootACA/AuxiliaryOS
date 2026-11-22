/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_BLUETOOTH_HC_H
#define EFI_PROTOCOL_BLUETOOTH_HC_H

#include <efi/efi_types.h>
#include <efi/efi_status.h>

#define EFI_BLUETOOTH_HC_PROTOCOL_GUID \
	{0xb3930571, 0xbeba, 0x4fc5, {0x92, 0x03, 0x94, 0x27, 0x24, 0x2e, 0x6a, 0x43}}

typedef struct efi_bluetooth_hc_protocol efi_bluetooth_hc_protocol;
typedef efi_status efiapi efi_bluetooth_hc_transfer_t(
	struct efi_bluetooth_hc_protocol *protocol, uintn_t *size, void *buffer, uintn_t timeout);
typedef efi_status efiapi efi_bluetooth_hc_callback_t(
	void *data, uintn_t length, void *context);
typedef efi_status efiapi efi_bluetooth_hc_async_receive_t(
	struct efi_bluetooth_hc_protocol *protocol, bool new_transfer, uintn_t interval,
	uintn_t length, efi_bluetooth_hc_callback_t *callback, void *context);

struct efi_bluetooth_hc_protocol {
	efi_bluetooth_hc_transfer_t *send_command;
	efi_bluetooth_hc_transfer_t *receive_event;
	efi_bluetooth_hc_async_receive_t *async_receive_event;
	efi_bluetooth_hc_transfer_t *send_acl_data;
	efi_bluetooth_hc_transfer_t *receive_acl_data;
	efi_bluetooth_hc_async_receive_t *async_receive_acl_data;
	efi_bluetooth_hc_transfer_t *send_sco_data;
	efi_bluetooth_hc_transfer_t *receive_sco_data;
	efi_bluetooth_hc_async_receive_t *async_receive_sco_data;
};

extern const efi_guid gEfiBluetoothHcProtocolGuid;

static_assert(sizeof(efi_bluetooth_hc_protocol) == 9 * sizeof(void *),
	"UEFI Bluetooth HC ABI");

#endif

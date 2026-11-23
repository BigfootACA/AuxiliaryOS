/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_BLUETOOTH_ATTRIBUTE_H
#define EFI_PROTOCOL_BLUETOOTH_ATTRIBUTE_H

#include <efi/efi_types.h>
#include <efi/efi_status.h>
#include <efi/protocols/bluetooth_config.h>

typedef struct efi_bluetooth_attribute_protocol efi_bluetooth_attribute_protocol;

typedef struct efi_bluetooth_attribute_callback_parameter {
	uint32_t version;
	uint8_t opcode;
	uint16_t handle;
} cdecl_attr_packed efi_bluetooth_attribute_callback_parameter;

typedef efi_status efiapi efi_bluetooth_attribute_callback_t(
	efi_bluetooth_attribute_protocol *protocol, void *data, uintn_t size, void *context);
typedef efi_status efiapi efi_bluetooth_attribute_send_request_t(
	efi_bluetooth_attribute_protocol *protocol, void *data, uintn_t size,
	efi_bluetooth_attribute_callback_t *callback, void *context);
typedef efi_status efiapi efi_bluetooth_attribute_register_t(
	efi_bluetooth_attribute_protocol *protocol,
	efi_bluetooth_attribute_callback_parameter *parameter,
	efi_bluetooth_attribute_callback_t *callback, void *context);
typedef efi_status efiapi efi_bluetooth_attribute_get_info_t(
	efi_bluetooth_attribute_protocol *protocol, uintn_t *size, void **info);

struct efi_bluetooth_attribute_protocol {
	efi_bluetooth_attribute_send_request_t *send_request;
	efi_bluetooth_attribute_register_t *register_notification;
	efi_bluetooth_attribute_get_info_t *get_service_info;
	efi_bluetooth_attribute_get_info_t *get_device_info;
};

extern const efi_guid gEfiBluetoothAttributeProtocolGuid;
extern const efi_guid gEfiBluetoothAttributeServiceBindingProtocolGuid;

static_assert(sizeof(efi_bluetooth_attribute_callback_parameter) == 7,
	"UEFI Bluetooth Attribute callback ABI");
static_assert(sizeof(efi_bluetooth_attribute_protocol) == 4 * sizeof(void *),
	"UEFI Bluetooth Attribute protocol ABI");

#endif

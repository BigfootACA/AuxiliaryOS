/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_BLUETOOTH_IO_H
#define EFI_PROTOCOL_BLUETOOTH_IO_H

#include <efi/efi_types.h>
#include <efi/efi_status.h>
#include <efi/protocols/bluetooth_config.h>

typedef struct efi_bluetooth_io_protocol efi_bluetooth_io_protocol;

typedef struct efi_bluetooth_io_device_info {
	uint32_t version;
	efi_bluetooth_address address;
	uint8_t page_scan_repetition_mode;
	uint8_t class_of_device[3];
	uint16_t clock_offset;
	int8_t rssi;
	uint8_t extended_inquiry_response[240];
} cdecl_attr_packed efi_bluetooth_io_device_info;

typedef efi_status efiapi efi_bluetooth_io_get_info_t(efi_bluetooth_io_protocol *protocol,
	uintn_t *size, void **info);
typedef efi_status efiapi efi_bluetooth_io_raw_send_t(efi_bluetooth_io_protocol *protocol,
	uintn_t *size, void *data, uintn_t timeout);
typedef efi_status efiapi efi_bluetooth_io_raw_receive_t(efi_bluetooth_io_protocol *protocol,
	uintn_t *size, void *data, uintn_t timeout);
typedef efi_status efiapi efi_bluetooth_io_raw_async_receive_t(efi_bluetooth_io_protocol *protocol,
	bool new_transfer, uintn_t interval, uintn_t size, void *callback, void *context);
typedef efi_status efiapi efi_bluetooth_io_send_t(efi_bluetooth_io_protocol *protocol,
	efi_handle handle, uintn_t *size, void *data, uintn_t timeout);
typedef efi_status efiapi efi_bluetooth_io_receive_t(efi_bluetooth_io_protocol *protocol,
	efi_handle handle, uintn_t *size, void **data, uintn_t timeout);
typedef efi_status efiapi efi_bluetooth_io_async_receive_t(efi_bluetooth_io_protocol *protocol,
	efi_handle handle, void *callback, void *context);
typedef efi_status efiapi efi_bluetooth_io_connect_t(efi_bluetooth_io_protocol *protocol,
	efi_handle *handle, uint16_t psm, uint16_t mtu, void *callback, void *context);
typedef efi_status efiapi efi_bluetooth_io_disconnect_t(efi_bluetooth_io_protocol *protocol,
	efi_handle handle);
typedef efi_status efiapi efi_bluetooth_io_register_service_t(efi_bluetooth_io_protocol *protocol,
	efi_handle *handle, uint16_t psm, uint16_t mtu, void *callback, void *context);

struct efi_bluetooth_io_protocol {
	efi_bluetooth_io_get_info_t *get_device_info;
	efi_bluetooth_io_get_info_t *get_sdp_info;
	efi_bluetooth_io_raw_send_t *raw_send;
	efi_bluetooth_io_raw_receive_t *raw_receive;
	efi_bluetooth_io_raw_async_receive_t *raw_async_receive;
	efi_bluetooth_io_send_t *send;
	efi_bluetooth_io_receive_t *receive;
	efi_bluetooth_io_async_receive_t *async_receive;
	efi_bluetooth_io_connect_t *connect;
	efi_bluetooth_io_disconnect_t *disconnect;
	efi_bluetooth_io_register_service_t *register_service;
};

extern const efi_guid gEfiBluetoothIoProtocolGuid;
extern const efi_guid gEfiBluetoothIoServiceBindingProtocolGuid;

static_assert(sizeof(efi_bluetooth_io_device_info) == 257,
	"UEFI Bluetooth IO device info ABI");
static_assert(sizeof(efi_bluetooth_io_protocol) == 11 * sizeof(void *),
	"UEFI Bluetooth IO protocol ABI");

#endif

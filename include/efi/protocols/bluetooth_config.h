/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_BLUETOOTH_CONFIG_H
#define EFI_PROTOCOL_BLUETOOTH_CONFIG_H

#include <efi/efi_types.h>
#include <efi/efi_status.h>

typedef struct efi_bluetooth_config_protocol efi_bluetooth_config_protocol;
typedef struct efi_bluetooth_address { uint8_t address[6]; } efi_bluetooth_address;

typedef struct efi_bluetooth_class {
	uint8_t format_minor;
	uint8_t major_service;
	uint8_t major_service_hi;
	uint8_t major_device;
} cdecl_attr_packed efi_bluetooth_class;

typedef struct efi_bluetooth_scan_info {
	efi_bluetooth_address address;
	uint8_t state;
	efi_bluetooth_class device_class;
	uint8_t name[248];
} cdecl_attr_packed efi_bluetooth_scan_info;

typedef enum efi_bluetooth_config_data_type {
	efi_bluetooth_data_device_name,
	efi_bluetooth_data_class,
	efi_bluetooth_data_remote_state,
	efi_bluetooth_data_sdp,
	efi_bluetooth_data_address,
	efi_bluetooth_data_discoverable,
	efi_bluetooth_data_paired_devices,
	efi_bluetooth_data_available_devices,
	efi_bluetooth_data_random_address,
	efi_bluetooth_data_rssi,
	efi_bluetooth_data_advertisement,
	efi_bluetooth_data_io_capability,
	efi_bluetooth_data_oob_flag,
	efi_bluetooth_data_key_type,
	efi_bluetooth_data_key_size,
} efi_bluetooth_config_data_type;

typedef efi_status efiapi efi_bluetooth_config_scan_callback_t(
	efi_bluetooth_config_protocol *protocol, void *context, efi_bluetooth_scan_info *info);
typedef efi_status efiapi efi_bluetooth_config_init_t(efi_bluetooth_config_protocol *protocol);
typedef efi_status efiapi efi_bluetooth_config_scan_t(efi_bluetooth_config_protocol *protocol,
	bool rescan, uint8_t scan_type, efi_bluetooth_config_scan_callback_t *callback, void *context);
typedef efi_status efiapi efi_bluetooth_config_connect_t(efi_bluetooth_config_protocol *protocol,
	efi_bluetooth_address *address);
typedef efi_status efiapi efi_bluetooth_config_disconnect_t(efi_bluetooth_config_protocol *protocol,
	efi_bluetooth_address *address, uint8_t reason);
typedef efi_status efiapi efi_bluetooth_config_get_data_t(efi_bluetooth_config_protocol *protocol,
	efi_bluetooth_config_data_type type, uintn_t *size, void *data);
typedef efi_status efiapi efi_bluetooth_config_set_data_t(efi_bluetooth_config_protocol *protocol,
	efi_bluetooth_config_data_type type, uintn_t size, void *data);
typedef efi_status efiapi efi_bluetooth_config_get_remote_data_t(
	efi_bluetooth_config_protocol *protocol, efi_bluetooth_config_data_type type,
	efi_bluetooth_address *address, uintn_t *size, void *data);
typedef efi_status efiapi efi_bluetooth_config_register_t(efi_bluetooth_config_protocol *protocol,
	void *callback, void *context);

struct efi_bluetooth_config_protocol {
	efi_bluetooth_config_init_t *init;
	efi_bluetooth_config_scan_t *scan;
	efi_bluetooth_config_connect_t *connect;
	efi_bluetooth_config_disconnect_t *disconnect;
	efi_bluetooth_config_get_data_t *get_data;
	efi_bluetooth_config_set_data_t *set_data;
	efi_bluetooth_config_get_remote_data_t *get_remote_data;
	efi_bluetooth_config_register_t *register_pin_callback;
	efi_bluetooth_config_register_t *register_get_link_key_callback;
	efi_bluetooth_config_register_t *register_set_link_key_callback;
	efi_bluetooth_config_register_t *register_connect_complete_callback;
};

extern const efi_guid gEfiBluetoothConfigProtocolGuid;

static_assert(sizeof(efi_bluetooth_scan_info) == 259, "UEFI Bluetooth scan info ABI");
static_assert(sizeof(efi_bluetooth_config_protocol) == 11 * sizeof(void *),
	"UEFI Bluetooth Config ABI");

#endif

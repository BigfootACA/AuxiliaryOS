/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_BLUETOOTH_LE_CONFIG_H
#define EFI_PROTOCOL_BLUETOOTH_LE_CONFIG_H

#include <efi/protocols/bluetooth_config.h>

typedef struct efi_bluetooth_le_config_protocol efi_bluetooth_le_config_protocol;
typedef struct efi_bluetooth_le_address { uint8_t address[6], type; } efi_bluetooth_le_address;

typedef struct efi_bluetooth_le_scan_parameter {
	uint32_t version;
	uint8_t scan_type;
	uint16_t scan_interval, scan_window;
	uint8_t filter_policy, advertisement_filter;
} efi_bluetooth_le_scan_parameter;

typedef struct efi_bluetooth_le_scan_info {
	efi_bluetooth_le_address address, direct_address;
	uint8_t state;
	int8_t rssi;
	uintn_t advertisement_size;
	void *advertisement;
} efi_bluetooth_le_scan_info;

typedef struct efi_bluetooth_le_connect_parameter {
	uint32_t version;
	uint16_t scan_interval, scan_window;
	uint16_t connection_interval_min, connection_interval_max;
	uint16_t connection_latency, supervision_timeout;
} efi_bluetooth_le_connect_parameter;

typedef enum efi_bluetooth_le_smp_event {
	efi_bluetooth_smp_authorization,
	efi_bluetooth_smp_oob_request,
	efi_bluetooth_smp_numeric_comparison,
} efi_bluetooth_le_smp_event;

typedef efi_status efiapi efi_bluetooth_le_scan_callback_t(
	efi_bluetooth_le_config_protocol *protocol, void *context, efi_bluetooth_le_scan_info *info);
typedef efi_status efiapi efi_bluetooth_le_smp_callback_t(
	efi_bluetooth_le_config_protocol *protocol, void *context, efi_bluetooth_le_address *address,
	efi_bluetooth_le_smp_event event, uintn_t size, void *data);
typedef efi_status efiapi efi_bluetooth_le_smp_get_t(
	efi_bluetooth_le_config_protocol *protocol, void *context, efi_bluetooth_le_address *address,
	uint32_t type, uintn_t *size, void *data);
typedef efi_status efiapi efi_bluetooth_le_smp_set_t(
	efi_bluetooth_le_config_protocol *protocol, void *context, efi_bluetooth_le_address *address,
	uint32_t type, uintn_t size, void *data);
typedef efi_status efiapi efi_bluetooth_le_connect_complete_t(
	efi_bluetooth_le_config_protocol *protocol, void *context, uint32_t type,
	efi_bluetooth_le_address *address, void *data, uintn_t size);

typedef efi_status efiapi efi_bluetooth_le_init_t(efi_bluetooth_le_config_protocol *protocol);
typedef efi_status efiapi efi_bluetooth_le_scan_t(efi_bluetooth_le_config_protocol *protocol,
	bool rescan, uint32_t timeout, efi_bluetooth_le_scan_parameter *parameters,
	efi_bluetooth_le_scan_callback_t *callback, void *context);
typedef efi_status efiapi efi_bluetooth_le_connect_t(efi_bluetooth_le_config_protocol *protocol,
	bool reconnect, bool bonding, efi_bluetooth_le_connect_parameter *parameters,
	efi_bluetooth_le_address *address);
typedef efi_status efiapi efi_bluetooth_le_disconnect_t(efi_bluetooth_le_config_protocol *protocol,
	efi_bluetooth_le_address *address, uint8_t reason);
typedef efi_status efiapi efi_bluetooth_le_get_data_t(efi_bluetooth_le_config_protocol *protocol,
	efi_bluetooth_config_data_type type, uintn_t *size, void *data);
typedef efi_status efiapi efi_bluetooth_le_set_data_t(efi_bluetooth_le_config_protocol *protocol,
	efi_bluetooth_config_data_type type, uintn_t size, void *data);
typedef efi_status efiapi efi_bluetooth_le_get_remote_data_t(efi_bluetooth_le_config_protocol *protocol,
	efi_bluetooth_config_data_type type, efi_bluetooth_le_address *address, uintn_t *size, void *data);
typedef efi_status efiapi efi_bluetooth_le_register_smp_t(efi_bluetooth_le_config_protocol *protocol,
	void *callback, void *context);
typedef efi_status efiapi efi_bluetooth_le_send_smp_t(efi_bluetooth_le_config_protocol *protocol,
	efi_bluetooth_le_address *address, efi_bluetooth_le_smp_event event, uintn_t size, void *data);
typedef efi_status efiapi efi_bluetooth_le_register_smp_get_t(
	efi_bluetooth_le_config_protocol *protocol, efi_bluetooth_le_smp_get_t *callback, void *context);
typedef efi_status efiapi efi_bluetooth_le_register_smp_set_t(
	efi_bluetooth_le_config_protocol *protocol, efi_bluetooth_le_smp_set_t *callback, void *context);
typedef efi_status efiapi efi_bluetooth_le_register_complete_t(
	efi_bluetooth_le_config_protocol *protocol, efi_bluetooth_le_connect_complete_t *callback,
	void *context);

struct efi_bluetooth_le_config_protocol {
	efi_bluetooth_le_init_t *init;
	efi_bluetooth_le_scan_t *scan;
	efi_bluetooth_le_connect_t *connect;
	efi_bluetooth_le_disconnect_t *disconnect;
	efi_bluetooth_le_get_data_t *get_data;
	efi_bluetooth_le_set_data_t *set_data;
	efi_bluetooth_le_get_remote_data_t *get_remote_data;
	efi_bluetooth_le_register_smp_t *register_smp_callback;
	efi_bluetooth_le_send_smp_t *send_smp_data;
	efi_bluetooth_le_register_smp_get_t *register_smp_get_data;
	efi_bluetooth_le_register_smp_set_t *register_smp_set_data;
	efi_bluetooth_le_register_complete_t *register_connect_complete;
};

extern const efi_guid gEfiBluetoothLeConfigProtocolGuid;

static_assert(sizeof(efi_bluetooth_le_address) == 7, "UEFI Bluetooth LE address ABI");
static_assert(sizeof(efi_bluetooth_le_scan_parameter) == 12, "UEFI Bluetooth LE scan ABI");
/*
 * UEFI Specification v2.10, Section 29.5 (EFI_BLUETOOTH_LE_CONFIG_PROTOCOL)
 * and Section 2.3.1 (natural data alignment):
 *   EFI_BLUETOOTH_LE_SCAN_INFO: 2 * 7-byte BLUETOOTH_LE_ADDRESS + UINT8 +
 *   INT8 = 16 bytes, followed by UINTN AdvertisementDataSize and
 *   VOID *AdvertisementData -> 32 bytes (64-bit) / 24 bytes (32-bit).
 */
static_assert(sizeof(efi_bluetooth_le_scan_info) == 16 + 2 * sizeof(void *),
	"UEFI Bluetooth LE scan info ABI");
static_assert(sizeof(efi_bluetooth_le_connect_parameter) == 16,
	"UEFI Bluetooth LE connect ABI");
static_assert(sizeof(efi_bluetooth_le_config_protocol) == 12 * sizeof(void *),
	"UEFI Bluetooth LE Config ABI");

#endif

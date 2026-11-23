/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_BINDING_CONTRACT_H
#define EFI_FIXTURE_BINDING_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/driver_binding.h>
#include<efi/protocols/loaded_image.h>

#define EFI_BINDING_FIXTURE_SIGNATURE SIGNATURE_64('B','I','N','D','T','E','S','T')
#define EFI_BINDING_ROOT_PROTOCOL_GUID {0x234A7411,0x4BB7,0x48F1,{0x97,0x22,0xA9,0x08,0x5F,0x2D,0x01,0x43}}
#define EFI_BINDING_BUS_PROTOCOL_GUID {0x234A7412,0x4BB7,0x48F1,{0x97,0x22,0xA9,0x08,0x5F,0x2D,0x01,0x43}}
#define EFI_BINDING_OWNER_PROTOCOL_GUID {0x234A7413,0x4BB7,0x48F1,{0x97,0x22,0xA9,0x08,0x5F,0x2D,0x01,0x43}}
#define EFI_BINDING_DEVICE_PROTOCOL_GUID {0x234A7414,0x4BB7,0x48F1,{0x97,0x22,0xA9,0x08,0x5F,0x2D,0x01,0x43}}
#define EFI_BINDING_SIDE_PROTOCOL_GUID {0x234A7415,0x4BB7,0x48F1,{0x97,0x22,0xA9,0x08,0x5F,0x2D,0x01,0x43}}
#define EFI_BINDING_CHILDREN 2
#define EFI_BINDING_TRACE_LIMIT 512
#define EFI_BINDING_PATH_BYTES (sizeof(vendor_device_path)+sizeof(efi_device_path_protocol))

typedef enum binding_driver_id{
	BINDING_HIGH,
	BINDING_LOW,
	BINDING_LEAF,
	BINDING_PLATFORM,
	BINDING_FAMILY_HIGH,
	BINDING_FAMILY_LOW,
	BINDING_BUS,
	BINDING_DRIVER_COUNT,
}binding_driver_id;

typedef enum binding_role{
	BINDING_BUS_DRIVER,
	BINDING_DEVICE_DRIVER,
}binding_role;

typedef enum binding_entry_mode{
	BINDING_ENTRY_NORMAL,
	BINDING_ENTRY_CREATE_ROOT,
}binding_entry_mode;

typedef enum binding_test_version{
	BINDING_VERSION_LOW=0x10,
	BINDING_VERSION_HIGH=0x90,
}binding_test_version;

typedef enum binding_operation{
	BINDING_SUPPORTED,
	BINDING_START,
	BINDING_STOP_CHILDREN,
	BINDING_STOP_PARENT,
}binding_operation;

typedef enum binding_stop_policy{
	BINDING_STOP_ALLOW,
	BINDING_STOP_DENY_CHILDREN,
	BINDING_STOP_DENY_PARENT,
	BINDING_STOP_ERROR_CHILDREN,
	BINDING_STOP_ERROR_PARENT,
}binding_stop_policy;

typedef struct binding_trace{
	binding_driver_id driver;
	binding_operation operation;
	efi_handle controller;
	uintn_t children;
	bool remaining;
}binding_trace;

typedef struct binding_fixture_state{
	uint64_t signature;
	efi_handle root;
	volatile unsigned trace_count;
	volatile bool failed;
	volatile unsigned child_pools;
	bool path_required;
	bool mutate_caller_path;
	efi_device_path_protocol*caller_path;
	uint8_t expected_path[EFI_BINDING_PATH_BYTES];
	bool reentrant_mutation;
	void*side_interface;
	void*side_replacement;
	uint64_t side_values[2];
	volatile unsigned reentrant_mutations;
	volatile efi_status reentrant_status;
	binding_trace trace[EFI_BINDING_TRACE_LIMIT];
}binding_fixture_state;

typedef struct binding_endpoint{
	uint64_t signature;
	binding_driver_id owner;
	efi_handle controller;
	efi_handle children[EFI_BINDING_CHILDREN];
}binding_endpoint;

typedef struct binding_driver_config{
	uint64_t signature;
	binding_fixture_state*shared;
	binding_driver_id id;
	binding_role role;
	binding_entry_mode entry_mode;
	uint32_t version;
	bool enabled;
	bool publish_supported_version;
	uint32_t supported_version_length;
	uint32_t supported_firmware_version;
	binding_stop_policy stop_policy;
	efi_handle stop_controller;
	unsigned stop_after;
	efi_handle image;
	efi_handle binding;
	efi_handle created_root;
	binding_endpoint*created_root_interface;
	volatile unsigned supported;
	volatile unsigned starts;
	volatile unsigned child_stops;
	volatile unsigned parent_stops;
	struct binding_concurrent_contract*concurrent;
}binding_driver_config;

#endif

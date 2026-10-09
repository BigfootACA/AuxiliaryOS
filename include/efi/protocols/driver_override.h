/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOLS_DRIVER_OVERRIDE_H
#define EFI_PROTOCOLS_DRIVER_OVERRIDE_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>
#include<efi/protocols/device_path.h>

#define EFI_PLATFORM_DRIVER_OVERRIDE_PROTOCOL_GUID {0x6b30c738,0xa391,0x11d4,{0x9a,0x3b,0x00,0x90,0x27,0x3f,0xc1,0x4d}}
#define EFI_DRIVER_FAMILY_OVERRIDE_PROTOCOL_GUID {0xb1ee129e,0xda36,0x4181,{0x91,0xf8,0x04,0xa4,0x92,0x37,0x66,0xa7}}
#define EFI_BUS_SPECIFIC_DRIVER_OVERRIDE_PROTOCOL_GUID {0x3bc1b285,0x8a15,0x4a82,{0xaa,0xbf,0x4d,0x7d,0x13,0xfb,0x32,0x65}}

typedef struct efi_platform_driver_override_protocol efi_platform_driver_override_protocol;
typedef struct efi_driver_family_override_protocol efi_driver_family_override_protocol;
typedef struct efi_bus_specific_driver_override_protocol efi_bus_specific_driver_override_protocol;

typedef efiapi efi_status(*efi_platform_override_get_driver)(efi_platform_driver_override_protocol*protocol,efi_handle controller,efi_handle*image);
typedef efiapi efi_status(*efi_platform_override_get_path)(
	efi_platform_driver_override_protocol*protocol,efi_handle controller,efi_device_path_protocol**path
);
typedef efiapi efi_status(*efi_platform_override_loaded)(
	efi_platform_driver_override_protocol*protocol,efi_handle controller,efi_device_path_protocol*path,efi_handle image
);
typedef efiapi uint32_t(*efi_family_override_get_version)(efi_driver_family_override_protocol*protocol);
typedef efiapi efi_status(*efi_bus_override_get_driver)(efi_bus_specific_driver_override_protocol*protocol,efi_handle*image);

struct efi_platform_driver_override_protocol{
	efi_platform_override_get_driver get_driver;
	efi_platform_override_get_path get_driver_path;
	efi_platform_override_loaded driver_loaded;
};

struct efi_driver_family_override_protocol{
	efi_family_override_get_version get_version;
};

struct efi_bus_specific_driver_override_protocol{
	efi_bus_override_get_driver get_driver;
};

extern const efi_guid gEfiPlatformDriverOverrideProtocolGuid;
extern const efi_guid gEfiDriverFamilyOverrideProtocolGuid;
extern const efi_guid gEfiBusSpecificDriverOverrideProtocolGuid;

#endif

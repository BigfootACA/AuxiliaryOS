/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_WRAPPER_VLAN_CONFIG_H
#define EFI_WRAPPER_VLAN_CONFIG_H
#include"../efi_types.h"
#include"../efi_status.h"

#define EFI_VLAN_CONFIG_PROTOCOL_GUID {0x9e23d768,0xd2f3,0x4366,{0x9f,0xc3,0x3a,0x7a,0xba,0x86,0x43,0x74}}

typedef struct efi_vlan_config_protocol efi_vlan_config_protocol;

typedef struct efi_vlan_find_data{
	uint16_t vlan_id;
	uint8_t priority;
}efi_vlan_find_data;

typedef efi_status(efiapi*efi_vlan_config_set)(efi_vlan_config_protocol*proto,uint16_t vlan_id,uint8_t priority);
typedef efi_status(efiapi*efi_vlan_config_find)(
	efi_vlan_config_protocol*proto,uint16_t*vlan_id,uint16_t*number_of_vlan,efi_vlan_find_data**entries
);
typedef efi_status(efiapi*efi_vlan_config_remove)(efi_vlan_config_protocol*proto,uint16_t vlan_id);

struct efi_vlan_config_protocol{
	efi_vlan_config_set set;
	efi_vlan_config_find find;
	efi_vlan_config_remove remove;
};

_Static_assert(sizeof(efi_vlan_config_protocol)==3*sizeof(void*),"EFI VLAN config protocol ABI");
extern const efi_guid gEfiVlanConfigProtocolGuid;
#endif

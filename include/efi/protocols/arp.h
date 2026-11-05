/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_WRAPPER_ARP_H
#define EFI_WRAPPER_ARP_H
#include"../efi_types.h"
#include"../efi_status.h"
#include"service_binding.h"

#define EFI_ARP_SERVICE_BINDING_PROTOCOL_GUID {0xf44c00ee,0x1f2c,0x4a00,{0xaa,0x09,0x1c,0x9f,0x3e,0x08,0x00,0xa3}}
#define EFI_ARP_PROTOCOL_GUID {0xf4b427bb,0xba21,0x4f16,{0xbc,0x4e,0x43,0xe4,0x16,0xab,0x61,0x9c}}

typedef struct efi_arp_protocol efi_arp_protocol;

typedef struct efi_arp_find_data{
	uint32_t size;
	uint8_t deny_flag;
	uint8_t static_flag;
	uint16_t hw_address_type;
	uint16_t sw_address_type;
	uint8_t hw_address_length;
	uint8_t sw_address_length;
}efi_arp_find_data;

typedef struct efi_arp_config_data{
	uint16_t sw_address_type;
	uint8_t sw_address_length;
	void*station_address;
	uint32_t entry_timeout;
	uint32_t retry_count;
	uint32_t retry_timeout;
}efi_arp_config_data;

typedef efi_status(efiapi*efi_arp_configure)(efi_arp_protocol*proto,efi_arp_config_data*config_data);
typedef efi_status(efiapi*efi_arp_add)(
	efi_arp_protocol*proto,uint8_t deny_flag,void*software_address,
	void*hardware_address,uint32_t timeout,uint8_t overwrite
);
typedef efi_status(efiapi*efi_arp_find)(
	efi_arp_protocol*proto,uint8_t by_sw_address,void*address_buffer,
	uint32_t*entry_length,uint32_t*entry_count,
	efi_arp_find_data**entries,uint8_t refresh
);
typedef efi_status(efiapi*efi_arp_delete)(efi_arp_protocol*proto,uint8_t by_sw_address,void*address_buffer);
typedef efi_status(efiapi*efi_arp_flush)(efi_arp_protocol*proto);
typedef efi_status(efiapi*efi_arp_request)(
	efi_arp_protocol*proto,void*target_sw_address,efi_event resolved_event,void*target_hw_address
);
typedef efi_status(efiapi*efi_arp_cancel)(
	efi_arp_protocol*proto,void*target_sw_address,efi_event resolved_event
);

struct efi_arp_protocol{
	efi_arp_configure configure;
	efi_arp_add add;
	efi_arp_find find;
	efi_arp_delete delete;
	efi_arp_flush flush;
	efi_arp_request request;
	efi_arp_cancel cancel;
};

_Static_assert(sizeof(efi_arp_find_data)==12,"EFI ARP find data ABI");
#if __SIZEOF_POINTER__ == 8
_Static_assert(sizeof(efi_arp_config_data)==32,"EFI ARP config ABI");
#else
_Static_assert(sizeof(efi_arp_config_data)==20,"EFI ARP config ABI");
#endif
_Static_assert(sizeof(efi_arp_protocol)==7*sizeof(void*),"EFI ARP protocol ABI");
extern const efi_guid gEfiArpServiceBindingProtocolGuid;
extern const efi_guid gEfiArpProtocolGuid;
#endif

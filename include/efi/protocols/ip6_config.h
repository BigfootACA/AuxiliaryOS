/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_WRAPPER_IP6_CONFIG_H
#define EFI_WRAPPER_IP6_CONFIG_H
#include<efi/efi_types.h>
#include<efi/efi_status.h>
#include<limits.h>

#define EFI_IP6_CONFIG_PROTOCOL_GUID {0x937fe521,0x95ae,0x4d1a,{0x89,0x29,0x48,0xbc,0xd9,0x0a,0xd3,0x1a}}

typedef enum efi_ip6_config_data_type{
	efi_ip6_config_interface,
	efi_ip6_config_alt_interface_id,
	efi_ip6_config_policy,
	efi_ip6_config_dup_addr_detect_transmits,
	efi_ip6_config_manual_address,
	efi_ip6_config_gateway,
	efi_ip6_config_dns_server,
	efi_ip6_config_maximum
}efi_ip6_config_data_type;

typedef enum efi_ip6_config_policy_value{
	efi_ip6_config_manual,
	efi_ip6_config_automatic
}efi_ip6_config_policy_value;

typedef struct efi_ip6_address_info{
	efi_ipv6_address address;
	uint8_t prefix_length;
}efi_ip6_address_info;

typedef struct efi_ip6_route_table{
	efi_ipv6_address gateway;
	efi_ipv6_address destination;
	uint8_t prefix_length;
}efi_ip6_route_table;

typedef struct efi_ip6_config_interface_info{
	char16 name[32];
	uint8_t if_type;
	uint32_t hw_address_size;
	efi_mac_address hw_address;
	uint32_t address_info_count;
	efi_ip6_address_info*address_info;
	uint32_t route_count;
	efi_ip6_route_table*route_table;
}efi_ip6_config_interface_info;

typedef struct efi_ip6_config_protocol efi_ip6_config_protocol;
struct efi_ip6_config_protocol{
	efi_status(efiapi*set_data)(efi_ip6_config_protocol*,efi_ip6_config_data_type,uintn_t,void*);
	efi_status(efiapi*get_data)(efi_ip6_config_protocol*,efi_ip6_config_data_type,uintn_t*,void*);
	efi_status(efiapi*register_data_notify)(efi_ip6_config_protocol*,efi_ip6_config_data_type,efi_event);
	efi_status(efiapi*unregister_data_notify)(efi_ip6_config_protocol*,efi_ip6_config_data_type,efi_event);
};

extern const efi_guid gEfiIp6ConfigProtocolGuid;

static_assert(sizeof(efi_ip6_address_info)==17,"UEFI IPv6 address info ABI");
static_assert(sizeof(efi_ip6_route_table)==33,"UEFI IPv6 route ABI");
static_assert(offsetof(efi_ip6_config_interface_info,address_info_count)==104,"UEFI IPv6 interface ABI");
static_assert(sizeof(((efi_ip6_config_interface_info*)0)->address_info)==sizeof(uintn_t),
	"UEFI IPv6 address pointer width");
static_assert(sizeof(((efi_ip6_config_interface_info*)0)->route_table)==sizeof(uintn_t),
	"UEFI IPv6 route pointer width");

#if UINTN_MAX > UINT32_MAX
static_assert(sizeof(efi_ip6_config_interface_info)==136,"UEFI IPv6 interface ABI");
static_assert(offsetof(efi_ip6_config_interface_info,address_info)==112,"UEFI IPv6 address pointer ABI");
static_assert(offsetof(efi_ip6_config_interface_info,route_count)==120,"UEFI IPv6 route count ABI");
static_assert(offsetof(efi_ip6_config_interface_info,route_table)==128,"UEFI IPv6 route pointer ABI");
#else
static_assert(sizeof(efi_ip6_config_interface_info)==120,"UEFI IPv6 interface ABI");
static_assert(offsetof(efi_ip6_config_interface_info,address_info)==108,"UEFI IPv6 address pointer ABI");
static_assert(offsetof(efi_ip6_config_interface_info,route_count)==112,"UEFI IPv6 route count ABI");
static_assert(offsetof(efi_ip6_config_interface_info,route_table)==116,"UEFI IPv6 route pointer ABI");
#endif

#endif

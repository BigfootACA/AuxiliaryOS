/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_WRAPPER_IP4_H
#define EFI_WRAPPER_IP4_H
#include"../efi_types.h"
#include"../efi_status.h"
#include"managed_network.h"
#include"service_binding.h"

#define EFI_IP4_SERVICE_BINDING_PROTOCOL_GUID {0xc51711e7,0xb4bf,0x404a,{0xbf,0xb8,0x0a,0x04,0x8e,0xf1,0xff,0xe4}}
#define EFI_IP4_PROTOCOL_GUID {0x41d94cd2,0x35b6,0x455a,{0x82,0x58,0xd4,0xe5,0x13,0x34,0xaa,0xdd}}

typedef struct efi_ip4_protocol efi_ip4_protocol;

typedef struct efi_ip4_address_pair{
	efi_handle instance_handle;
	efi_ipv4_address ip4_address;
	efi_ipv4_address subnet_mask;
}efi_ip4_address_pair;

typedef struct efi_ip4_variable_data{
	efi_handle driver_handle;
	uint32_t address_count;
	efi_ip4_address_pair address_pairs[1];
}efi_ip4_variable_data;

typedef struct efi_ip4_config_data{
	uint8_t default_protocol;
	uint8_t accept_any_protocol;
	uint8_t accept_icmp_errors;
	uint8_t accept_broadcast;
	uint8_t accept_promiscuous;
	uint8_t use_default_address;
	efi_ipv4_address station_address;
	efi_ipv4_address subnet_mask;
	uint8_t type_of_service;
	uint8_t time_to_live;
	uint8_t do_not_fragment;
	uint8_t raw_data;
	uint32_t receive_timeout;
	uint32_t transmit_timeout;
}efi_ip4_config_data;

typedef struct efi_ip4_route_table{
	efi_ipv4_address subnet_address;
	efi_ipv4_address subnet_mask;
	efi_ipv4_address gateway_address;
}efi_ip4_route_table;

typedef struct efi_ip4_icmp_type{
	uint8_t type;
	uint8_t code;
}efi_ip4_icmp_type;

typedef struct efi_ip4_mode_data{
	uint8_t is_started;
	uint32_t max_packet_size;
	efi_ip4_config_data config_data;
	uint8_t is_configured;
	uint32_t group_count;
	efi_ipv4_address*group_table;
	uint32_t route_count;
	efi_ip4_route_table*route_table;
	uint32_t icmp_type_count;
	efi_ip4_icmp_type*icmp_type_list;
}efi_ip4_mode_data;

typedef struct cdecl_attr(packed) efi_ip4_header{
	uint8_t header_length:4;
	uint8_t version:4;
	uint8_t type_of_service;
	uint16_t total_length;
	uint16_t identification;
	uint16_t fragmentation;
	uint8_t time_to_live;
	uint8_t protocol;
	uint16_t checksum;
	efi_ipv4_address source_address;
	efi_ipv4_address destination_address;
}efi_ip4_header;

typedef struct efi_ip4_fragment_data{
	uint32_t fragment_length;
	void*fragment_buffer;
}efi_ip4_fragment_data;

typedef struct efi_ip4_receive_data{
	efi_time time_stamp;
	efi_event recycle_signal;
	uint32_t header_length;
	efi_ip4_header*header;
	uint32_t options_length;
	void*options;
	uint32_t data_length;
	uint32_t fragment_count;
	efi_ip4_fragment_data fragment_table[1];
}efi_ip4_receive_data;

typedef struct efi_ip4_override_data{
	efi_ipv4_address source_address;
	efi_ipv4_address gateway_address;
	uint8_t protocol;
	uint8_t type_of_service;
	uint8_t time_to_live;
	uint8_t do_not_fragment;
}efi_ip4_override_data;

typedef struct efi_ip4_transmit_data{
	efi_ipv4_address destination_address;
	efi_ip4_override_data*override_data;
	uint32_t options_length;
	void*options_buffer;
	uint32_t total_data_length;
	uint32_t fragment_count;
	efi_ip4_fragment_data fragment_table[1];
}efi_ip4_transmit_data;

typedef struct efi_ip4_completion_token{
	efi_event event;
	efi_status status;
	union{
		efi_ip4_receive_data*rx_data;
		efi_ip4_transmit_data*tx_data;
	}packet;
}efi_ip4_completion_token;

typedef efi_status(efiapi*efi_ip4_get_mode_data)(
	efi_ip4_protocol*proto,
	efi_ip4_mode_data*ip4_mode_data,
	efi_managed_network_config_data*mnp_config_data,
	efi_simple_network_mode*snp_mode_data
);
typedef efi_status(efiapi*efi_ip4_configure)(efi_ip4_protocol*proto,efi_ip4_config_data*ip_config_data);
typedef efi_status(efiapi*efi_ip4_groups)(efi_ip4_protocol*proto,uint8_t join_flag,efi_ipv4_address*multicast_address);
typedef efi_status(efiapi*efi_ip4_routes)(
	efi_ip4_protocol*proto,uint8_t delete_route,efi_ipv4_address*subnet_address,
	efi_ipv4_address*subnet_mask,efi_ipv4_address*gateway_address
);
typedef efi_status(efiapi*efi_ip4_transmit)(efi_ip4_protocol*proto,efi_ip4_completion_token*token);
typedef efi_status(efiapi*efi_ip4_receive)(efi_ip4_protocol*proto,efi_ip4_completion_token*token);
typedef efi_status(efiapi*efi_ip4_cancel)(efi_ip4_protocol*proto,efi_ip4_completion_token*token);
typedef efi_status(efiapi*efi_ip4_poll)(efi_ip4_protocol*proto);

struct efi_ip4_protocol{
	efi_ip4_get_mode_data get_mode_data;
	efi_ip4_configure configure;
	efi_ip4_groups groups;
	efi_ip4_routes routes;
	efi_ip4_transmit transmit;
	efi_ip4_receive receive;
	efi_ip4_cancel cancel;
	efi_ip4_poll poll;
};

_Static_assert(sizeof(efi_ip4_config_data)==28,"EFI IP4 config ABI");
_Static_assert(sizeof(efi_ip4_header)==20,"EFI IP4 header ABI");
_Static_assert(sizeof(efi_ip4_completion_token)==2*sizeof(void*)+sizeof(uintn_t),"EFI IP4 completion token ABI");
_Static_assert(sizeof(efi_ip4_protocol)==8*sizeof(void*),"EFI IP4 protocol ABI");
extern const efi_guid gEfiIp4ServiceBindingProtocolGuid;
extern const efi_guid gEfiIp4ProtocolGuid;
#endif

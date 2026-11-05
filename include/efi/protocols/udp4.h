/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_WRAPPER_UDP4_H
#define EFI_WRAPPER_UDP4_H
#include"ip4.h"

#define EFI_UDP4_SERVICE_BINDING_PROTOCOL_GUID {0x83f01464,0x99bd,0x45e5,{0xb3,0x83,0xaf,0x63,0x05,0xd8,0xe9,0xe6}}
#define EFI_UDP4_PROTOCOL_GUID {0x3ad9df29,0x4501,0x478d,{0xb1,0xf8,0x7f,0x7f,0xe7,0x0e,0x50,0xf3}}

typedef struct efi_udp4_protocol efi_udp4_protocol;

typedef struct efi_udp4_fragment_data{
	uint32_t fragment_length;
	void*fragment_buffer;
}efi_udp4_fragment_data;

typedef struct efi_udp4_session_data{
	efi_ipv4_address source_address;
	uint16_t source_port;
	efi_ipv4_address destination_address;
	uint16_t destination_port;
}efi_udp4_session_data;

typedef struct efi_udp4_config_data{
	uint8_t accept_broadcast;
	uint8_t accept_promiscuous;
	uint8_t accept_any_port;
	uint8_t allow_duplicate_port;
	uint8_t type_of_service;
	uint8_t time_to_live;
	uint8_t do_not_fragment;
	uint32_t receive_timeout;
	uint32_t transmit_timeout;
	uint8_t use_default_address;
	efi_ipv4_address station_address;
	efi_ipv4_address subnet_mask;
	uint16_t station_port;
	efi_ipv4_address remote_address;
	uint16_t remote_port;
}efi_udp4_config_data;

typedef struct efi_udp4_transmit_data{
	efi_udp4_session_data*udp_session_data;
	efi_ipv4_address*gateway_address;
	uint32_t data_length;
	uint32_t fragment_count;
	efi_udp4_fragment_data fragment_table[1];
}efi_udp4_transmit_data;

typedef struct efi_udp4_receive_data{
	efi_time time_stamp;
	efi_event recycle_signal;
	efi_udp4_session_data udp_session;
	uint32_t data_length;
	uint32_t fragment_count;
	efi_udp4_fragment_data fragment_table[1];
}efi_udp4_receive_data;

typedef struct efi_udp4_completion_token{
	efi_event event;
	efi_status status;
	union{
		efi_udp4_receive_data*rx_data;
		efi_udp4_transmit_data*tx_data;
	}packet;
}efi_udp4_completion_token;

typedef efi_status(efiapi*efi_udp4_get_mode_data)(
	efi_udp4_protocol*proto,efi_udp4_config_data*udp4_config_data,
	efi_ip4_mode_data*ip4_mode_data,efi_managed_network_config_data*mnp_config_data,
	efi_simple_network_mode*snp_mode_data
);
typedef efi_status(efiapi*efi_udp4_configure)(efi_udp4_protocol*proto,efi_udp4_config_data*udp_config_data);
typedef efi_status(efiapi*efi_udp4_groups)(efi_udp4_protocol*proto,uint8_t join_flag,efi_ipv4_address*multicast_address);
typedef efi_status(efiapi*efi_udp4_routes)(
	efi_udp4_protocol*proto,uint8_t delete_route,efi_ipv4_address*subnet_address,
	efi_ipv4_address*subnet_mask,efi_ipv4_address*gateway_address
);
typedef efi_status(efiapi*efi_udp4_transmit)(efi_udp4_protocol*proto,efi_udp4_completion_token*token);
typedef efi_status(efiapi*efi_udp4_receive)(efi_udp4_protocol*proto,efi_udp4_completion_token*token);
typedef efi_status(efiapi*efi_udp4_cancel)(efi_udp4_protocol*proto,efi_udp4_completion_token*token);
typedef efi_status(efiapi*efi_udp4_poll)(efi_udp4_protocol*proto);

struct efi_udp4_protocol{
	efi_udp4_get_mode_data get_mode_data;
	efi_udp4_configure configure;
	efi_udp4_groups groups;
	efi_udp4_routes routes;
	efi_udp4_transmit transmit;
	efi_udp4_receive receive;
	efi_udp4_cancel cancel;
	efi_udp4_poll poll;
};

_Static_assert(sizeof(efi_udp4_config_data)==36,"EFI UDP4 config ABI");
_Static_assert(sizeof(efi_udp4_session_data)==12,"EFI UDP4 session ABI");
_Static_assert(sizeof(efi_udp4_protocol)==8*sizeof(void*),"EFI UDP4 protocol ABI");
extern const efi_guid gEfiUdp4ServiceBindingProtocolGuid;
extern const efi_guid gEfiUdp4ProtocolGuid;
#endif

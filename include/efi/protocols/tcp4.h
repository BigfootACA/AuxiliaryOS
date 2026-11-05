/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_WRAPPER_TCP4_H
#define EFI_WRAPPER_TCP4_H
#include"ip4.h"

#define EFI_TCP4_SERVICE_BINDING_PROTOCOL_GUID {0x00720665,0x67eb,0x4a99,{0xba,0xf7,0xd3,0xc3,0x3a,0x1c,0x7c,0xc9}}
#define EFI_TCP4_PROTOCOL_GUID {0x65530bc7,0xa359,0x410f,{0xb0,0x10,0x5a,0xad,0xc7,0xec,0x2b,0x62}}

typedef struct efi_tcp4_protocol efi_tcp4_protocol;

typedef struct efi_tcp4_access_point{
	uint8_t use_default_address;
	efi_ipv4_address station_address;
	efi_ipv4_address subnet_mask;
	uint16_t station_port;
	efi_ipv4_address remote_address;
	uint16_t remote_port;
	uint8_t active_flag;
}efi_tcp4_access_point;

typedef struct efi_tcp4_option{
	uint32_t receive_buffer_size;
	uint32_t send_buffer_size;
	uint32_t max_syn_backlog;
	uint32_t connection_timeout;
	uint32_t data_retries;
	uint32_t fin_timeout;
	uint32_t time_wait_timeout;
	uint32_t keep_alive_probes;
	uint32_t keep_alive_time;
	uint32_t keep_alive_interval;
	uint8_t enable_nagle;
	uint8_t enable_timestamp;
	uint8_t enable_window_scaling;
	uint8_t enable_selective_ack;
	uint8_t enable_path_mtu_discovery;
}efi_tcp4_option;

typedef struct efi_tcp4_config_data{
	uint8_t type_of_service;
	uint8_t time_to_live;
	efi_tcp4_access_point access_point;
	efi_tcp4_option*control_option;
}efi_tcp4_config_data;

typedef enum efi_tcp4_connection_state{
	efi_tcp4_state_closed=0,
	efi_tcp4_state_listen=1,
	efi_tcp4_state_syn_sent=2,
	efi_tcp4_state_syn_received=3,
	efi_tcp4_state_established=4,
	efi_tcp4_state_fin_wait1=5,
	efi_tcp4_state_fin_wait2=6,
	efi_tcp4_state_closing=7,
	efi_tcp4_state_time_wait=8,
	efi_tcp4_state_close_wait=9,
	efi_tcp4_state_last_ack=10
}efi_tcp4_connection_state;

typedef struct efi_tcp4_completion_token{
	efi_event event;
	efi_status status;
}efi_tcp4_completion_token;

typedef struct efi_tcp4_connection_token{
	efi_tcp4_completion_token completion_token;
}efi_tcp4_connection_token;

typedef struct efi_tcp4_listen_token{
	efi_tcp4_completion_token completion_token;
	efi_handle new_child_handle;
}efi_tcp4_listen_token;

typedef struct efi_tcp4_fragment_data{
	uint32_t fragment_length;
	void*fragment_buffer;
}efi_tcp4_fragment_data;

typedef struct efi_tcp4_receive_data{
	uint8_t urgent_flag;
	uint32_t data_length;
	uint32_t fragment_count;
	efi_tcp4_fragment_data fragment_table[1];
}efi_tcp4_receive_data;

typedef struct efi_tcp4_transmit_data{
	uint8_t push;
	uint8_t urgent;
	uint32_t data_length;
	uint32_t fragment_count;
	efi_tcp4_fragment_data fragment_table[1];
}efi_tcp4_transmit_data;

typedef struct efi_tcp4_io_token{
	efi_tcp4_completion_token completion_token;
	union{
		efi_tcp4_receive_data*rx_data;
		efi_tcp4_transmit_data*tx_data;
	}packet;
}efi_tcp4_io_token;

typedef struct efi_tcp4_close_token{
	efi_tcp4_completion_token completion_token;
	uint8_t abort_on_close;
}efi_tcp4_close_token;

typedef efi_status(efiapi*efi_tcp4_get_mode_data)(
	efi_tcp4_protocol*proto,efi_tcp4_connection_state*tcp4_state,
	efi_tcp4_config_data*tcp4_config_data,efi_ip4_mode_data*ip4_mode_data,
	efi_managed_network_config_data*mnp_config_data,efi_simple_network_mode*snp_mode_data
);
typedef efi_status(efiapi*efi_tcp4_configure)(efi_tcp4_protocol*proto,efi_tcp4_config_data*tcp_config_data);
typedef efi_status(efiapi*efi_tcp4_routes)(
	efi_tcp4_protocol*proto,uint8_t delete_route,efi_ipv4_address*subnet_address,
	efi_ipv4_address*subnet_mask,efi_ipv4_address*gateway_address
);
typedef efi_status(efiapi*efi_tcp4_connect)(efi_tcp4_protocol*proto,efi_tcp4_connection_token*connection_token);
typedef efi_status(efiapi*efi_tcp4_accept)(efi_tcp4_protocol*proto,efi_tcp4_listen_token*listen_token);
typedef efi_status(efiapi*efi_tcp4_transmit)(efi_tcp4_protocol*proto,efi_tcp4_io_token*token);
typedef efi_status(efiapi*efi_tcp4_receive)(efi_tcp4_protocol*proto,efi_tcp4_io_token*token);
typedef efi_status(efiapi*efi_tcp4_close)(efi_tcp4_protocol*proto,efi_tcp4_close_token*close_token);
typedef efi_status(efiapi*efi_tcp4_cancel)(efi_tcp4_protocol*proto,efi_tcp4_completion_token*token);
typedef efi_status(efiapi*efi_tcp4_poll)(efi_tcp4_protocol*proto);

struct efi_tcp4_protocol{
	efi_tcp4_get_mode_data get_mode_data;
	efi_tcp4_configure configure;
	efi_tcp4_routes routes;
	efi_tcp4_connect connect;
	efi_tcp4_accept accept;
	efi_tcp4_transmit transmit;
	efi_tcp4_receive receive;
	efi_tcp4_close close;
	efi_tcp4_cancel cancel;
	efi_tcp4_poll poll;
};

_Static_assert(sizeof(efi_tcp4_access_point)==20,"EFI TCP4 access point ABI");
_Static_assert(sizeof(efi_tcp4_config_data)==24+sizeof(void*),"EFI TCP4 config ABI");
_Static_assert(sizeof(efi_tcp4_protocol)==10*sizeof(void*),"EFI TCP4 protocol ABI");
extern const efi_guid gEfiTcp4ServiceBindingProtocolGuid;
extern const efi_guid gEfiTcp4ProtocolGuid;
#endif

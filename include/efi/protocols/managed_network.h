/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_WRAPPER_MANAGED_NETWORK_H
#define EFI_WRAPPER_MANAGED_NETWORK_H
#include"simple_network.h"

#define EFI_MANAGED_NETWORK_SERVICE_BINDING_PROTOCOL_GUID {0xf36ff770,0xa7e1,0x42cf,{0x9e,0xd2,0x56,0xf0,0xf2,0x71,0xf4,0x4c}}
#define EFI_MANAGED_NETWORK_PROTOCOL_GUID {0x7ab33a91,0xace5,0x4326,{0xb5,0x72,0xe7,0xee,0x33,0xd3,0x9f,0x16}}

typedef struct efi_managed_network_config_data{
	uint32_t received_queue_timeout_value;
	uint32_t transmit_queue_timeout_value;
	uint16_t protocol_type_filter;
	uint8_t enable_unicast_receive;
	uint8_t enable_multicast_receive;
	uint8_t enable_broadcast_receive;
	uint8_t enable_promiscuous_receive;
	uint8_t flush_queues_on_reset;
	uint8_t enable_receive_timestamps;
	uint8_t disable_background_polling;
}efi_managed_network_config_data;

typedef struct efi_managed_network_protocol efi_managed_network_protocol;

typedef struct efi_managed_network_receive_data {
	efi_time timestamp;
	efi_event recycle_event;
	uint32_t packet_length;
	uint32_t header_length;
	uint32_t address_length;
	uint32_t data_length;
	uint8_t broadcast_flag;
	uint8_t multicast_flag;
	uint8_t promiscuous_flag;
	uint16_t protocol_type;
	void *destination_address;
	void *source_address;
	void *media_header;
	void *packet_data;
} efi_managed_network_receive_data;

typedef struct efi_managed_network_fragment_data {
	uint32_t fragment_length;
	void *fragment_buffer;
} efi_managed_network_fragment_data;

typedef struct efi_managed_network_transmit_data {
	efi_mac_address *destination_address;
	efi_mac_address *source_address;
	uint16_t protocol_type;
	uint32_t data_length;
	uint16_t header_length;
	uint16_t fragment_count;
	efi_managed_network_fragment_data fragment_table[1];
} efi_managed_network_transmit_data;

typedef struct efi_managed_network_completion_token {
	efi_event event;
	efi_status status;
	union {
		efi_managed_network_receive_data *rx_data;
		efi_managed_network_transmit_data *tx_data;
	} packet;
} efi_managed_network_completion_token;

struct efi_managed_network_protocol {
	efiapi efi_status (*get_mode_data)(efi_managed_network_protocol *,
					  efi_managed_network_config_data *,
					  efi_simple_network_mode *);
	efiapi efi_status (*configure)(efi_managed_network_protocol *,
				      efi_managed_network_config_data *);
	efiapi efi_status (*mcast_ip_to_mac)(efi_managed_network_protocol *,
					    uint8_t, efi_ip_address *,
					    efi_mac_address *);
	efiapi efi_status (*groups)(efi_managed_network_protocol *, uint8_t,
				   efi_mac_address *);
	efiapi efi_status (*transmit)(efi_managed_network_protocol *,
				     efi_managed_network_completion_token *);
	efiapi efi_status (*receive)(efi_managed_network_protocol *,
				    efi_managed_network_completion_token *);
	efiapi efi_status (*cancel)(efi_managed_network_protocol *,
				   efi_managed_network_completion_token *);
	efiapi efi_status (*poll)(efi_managed_network_protocol *);
};

EFI_ABI_ASSERT(efi_managed_network_config_data,20,20);
EFI_ABI_ASSERT(efi_managed_network_protocol, 32, 64);
extern const efi_guid gEfiManagedNetworkServiceBindingProtocolGuid;
extern const efi_guid gEfiManagedNetworkProtocolGuid;
#endif

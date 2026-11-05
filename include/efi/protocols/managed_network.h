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

_Static_assert(sizeof(efi_managed_network_config_data)==20,"EFI managed network config ABI");
extern const efi_guid gEfiManagedNetworkServiceBindingProtocolGuid;
extern const efi_guid gEfiManagedNetworkProtocolGuid;
#endif

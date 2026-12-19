#ifndef EFI_WRAPPER_DHCP4_H
#define EFI_WRAPPER_DHCP4_H
#include "ip4.h"

#define EFI_DHCP4_SERVICE_BINDING_PROTOCOL_GUID \
	{ 0x9d9a39d8,                           \
	  0xbd42,                               \
	  0x4a73,                               \
	  { 0xa4, 0xd5, 0x8e, 0xe9, 0x4b, 0xe1, 0x13, 0x80 } }
#define EFI_DHCP4_PROTOCOL_GUID \
	{ 0x8a219718,           \
	  0x4ef5,               \
	  0x4761,               \
	  { 0x91, 0xc8, 0xc0, 0xf0, 0x4b, 0xda, 0x9e, 0x56 } }

typedef struct efi_dhcp4_protocol efi_dhcp4_protocol;
typedef struct efi_dhcp4_packet_option {
	uint8_t opcode;
	uint8_t length;
	uint8_t data[];
} efi_dhcp4_packet_option;

typedef struct efi_dhcp4_packet {
	uint32_t size;
	uint32_t length;
	uint8_t packet[];
} efi_dhcp4_packet;

typedef struct efi_dhcp4_config_data {
	uint32_t discover_try_count;
	uint32_t *discover_timeout;
	uint32_t request_try_count;
	uint32_t *request_timeout;
	efi_ipv4_address client_address;
	void *callback;
	void *callback_context;
	uint32_t option_count;
	efi_dhcp4_packet_option **option_list;
} efi_dhcp4_config_data;

typedef struct efi_dhcp4_mode_data {
	uint32_t state;
	efi_dhcp4_config_data config_data;
	efi_ipv4_address client_address;
	efi_mac_address client_mac_address;
	efi_ipv4_address server_address;
	efi_ipv4_address router_address;
	efi_ipv4_address subnet_mask;
	uint32_t lease_time;
	efi_dhcp4_packet *reply_packet;
} efi_dhcp4_mode_data;

typedef struct efi_dhcp4_listen_point {
	efi_ipv4_address listen_address;
	efi_ipv4_address subnet_mask;
	uint16_t listen_port;
} efi_dhcp4_listen_point;

typedef struct efi_dhcp4_transmit_receive_token {
	efi_status status;
	efi_event completion_event;
	efi_ipv4_address remote_address;
	uint16_t remote_port;
	efi_ipv4_address gateway_address;
	uint32_t listen_point_count;
	efi_dhcp4_listen_point *listen_points;
	uint32_t timeout_value;
	efi_dhcp4_packet *packet;
	uint32_t response_count;
	efi_dhcp4_packet *response_list;
} efi_dhcp4_transmit_receive_token;

struct efi_dhcp4_protocol {
	efiapi efi_status (*get_mode_data)(efi_dhcp4_protocol *,
					  efi_dhcp4_mode_data *);
	efiapi efi_status (*configure)(efi_dhcp4_protocol *,
				      efi_dhcp4_config_data *);
	efiapi efi_status (*start)(efi_dhcp4_protocol *, efi_event);
	efiapi efi_status (*renew_rebind)(efi_dhcp4_protocol *, uint8_t,
					 efi_event);
	efiapi efi_status (*release)(efi_dhcp4_protocol *);
	efiapi efi_status (*stop)(efi_dhcp4_protocol *);
	efiapi efi_status (*build)(efi_dhcp4_protocol *, efi_dhcp4_packet *,
				  uint32_t, uint8_t *, uint32_t,
				  efi_dhcp4_packet_option **,
				  efi_dhcp4_packet **);
	efiapi efi_status (*transmit_receive)(
		efi_dhcp4_protocol *, efi_dhcp4_transmit_receive_token *);
	efiapi efi_status (*parse)(efi_dhcp4_protocol *, efi_dhcp4_packet *,
				  uint32_t *, efi_dhcp4_packet_option **);
};

EFI_ABI_ASSERT(efi_dhcp4_protocol, 36, 72);
extern const efi_guid gEfiDhcp4ServiceBindingProtocolGuid;
extern const efi_guid gEfiDhcp4ProtocolGuid;
#endif

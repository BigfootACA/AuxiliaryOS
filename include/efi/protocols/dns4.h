#ifndef EFI_WRAPPER_DNS4_H
#define EFI_WRAPPER_DNS4_H
#include "ip4.h"

#define EFI_DNS4_SERVICE_BINDING_PROTOCOL_GUID \
	{ 0xb625b186,                          \
	  0xe063,                              \
	  0x44f7,                              \
	  { 0x89, 0x05, 0x6a, 0x74, 0xdc, 0x6f, 0x52, 0xb4 } }
#define EFI_DNS4_PROTOCOL_GUID \
	{ 0xae3d28cc,          \
	  0xe05b,              \
	  0x4fa1,              \
	  { 0xa0, 0x11, 0x7e, 0xb5, 0x5a, 0x3f, 0x14, 0x01 } }

typedef struct efi_dns4_protocol efi_dns4_protocol;

typedef struct efi_dns4_config_data {
	uintn_t dns_server_list_count;
	efi_ipv4_address *dns_server_list;
	uint8_t use_default_setting;
	uint8_t enable_dns_cache;
	uint8_t protocol;
	efi_ipv4_address station_ip;
	efi_ipv4_address subnet_mask;
	uint16_t local_port;
	uint32_t retry_count;
	uint32_t retry_interval;
} efi_dns4_config_data;

typedef struct efi_dns4_cache_entry {
	char16 *host_name;
	efi_ipv4_address *ip_address;
	uint32_t timeout;
} efi_dns4_cache_entry;

typedef struct efi_dns4_mode_data {
	efi_dns4_config_data config;
	uint32_t server_count;
	efi_ipv4_address *server_list;
	uint32_t cache_count;
	efi_dns4_cache_entry *cache_list;
} efi_dns4_mode_data;

typedef struct efi_dns4_host_to_addr_data {
	uint32_t ip_count;
	efi_ipv4_address *ip_list;
} efi_dns4_host_to_addr_data;

typedef struct efi_dns4_completion_token {
	efi_event event;
	efi_status status;
	uint32_t retry_count;
	uint32_t retry_interval;
	union {
		efi_dns4_host_to_addr_data *host_to_addr;
		void *other;
	} response;
} efi_dns4_completion_token;

struct efi_dns4_protocol {
	efiapi efi_status (*get_mode_data)(efi_dns4_protocol *,
					  efi_dns4_mode_data *);
	efiapi efi_status (*configure)(efi_dns4_protocol *,
				      efi_dns4_config_data *);
	efiapi efi_status (*host_name_to_ip)(efi_dns4_protocol *, char16 *,
					    efi_dns4_completion_token *);
	efiapi efi_status (*ip_to_host_name)(efi_dns4_protocol *,
					    efi_ipv4_address,
					    efi_dns4_completion_token *);
	efiapi efi_status (*general_lookup)(efi_dns4_protocol *, char *,
					   uint16_t, uint16_t,
					   efi_dns4_completion_token *);
	efiapi efi_status (*update_dns_cache)(efi_dns4_protocol *, uint8_t,
					     uint8_t, efi_dns4_cache_entry);
	efiapi efi_status (*poll)(efi_dns4_protocol *);
	efiapi efi_status (*cancel)(efi_dns4_protocol *,
				   efi_dns4_completion_token *);
};

EFI_ABI_ASSERT(efi_dns4_protocol, 32, 64);
extern const efi_guid gEfiDns4ServiceBindingProtocolGuid;
extern const efi_guid gEfiDns4ProtocolGuid;
#endif

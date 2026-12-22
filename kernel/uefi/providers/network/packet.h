#ifndef EFI_NETWORK_PACKET_H
#define EFI_NETWORK_PACKET_H

#define EFI_NET_DHCP_PACKET_MAX 1024U

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct efi_net_dhcp_reply {
	uint8_t type;
	uint8_t address[4];
	uint8_t server[4];
	uint8_t mask[4];
	uint8_t router[4];
	uint8_t dns[4];
	uint32_t lease_seconds;
	uint32_t renew_seconds;
	uint32_t rebind_seconds;
} efi_net_dhcp_reply;

enum { EFI_NET_DNS_INVALID, EFI_NET_DNS_ANSWER, EFI_NET_DNS_NOT_FOUND };

bool efi_net_dhcp_parse(const uint8_t *packet, size_t length, uint32_t xid,
			const uint8_t mac[6], efi_net_dhcp_reply *reply);
bool efi_net_dhcp_timers(const efi_net_dhcp_reply *reply, uint64_t *renew_ms,
			 uint64_t *rebind_ms);
int efi_net_dns_parse(const uint8_t *packet, size_t length, uint16_t xid,
		      const char *question, uint8_t address[4]);
bool efi_net_dhcp_build(uint8_t *packet, size_t capacity, uint32_t xid,
			const uint8_t mac[6], uint8_t type,
			const uint8_t address[4], const uint8_t server[4],
			size_t *length);
bool efi_net_dhcp_build_lease(uint8_t *packet, size_t capacity, uint32_t xid,
			      const uint8_t mac[6], uint8_t type,
			      const uint8_t address[4], const uint8_t server[4],
			      bool broadcast, size_t *length);
bool efi_net_dhcp_frame_build(uint8_t *frame, size_t capacity,
			      const uint8_t source_mac[6],
			      const uint8_t destination_mac[6],
			      const uint8_t source_ip[4],
			      const uint8_t destination_ip[4], uint16_t source_port,
			      uint16_t destination_port, const uint8_t *payload,
			      size_t payload_length, size_t *length);
bool efi_net_dhcp_frame_parse(const uint8_t *frame, size_t length,
			      const uint8_t local_mac[6], const uint8_t **payload,
			      size_t *payload_length, uint8_t source_mac[6],
			      bool checksum_validated);
bool efi_net_dns_build(uint8_t *packet, size_t capacity, uint16_t xid,
		       const char *question, size_t *length);

#endif

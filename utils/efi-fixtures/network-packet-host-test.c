#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../kernel/uefi/providers/network/packet.h"

static unsigned checks;
static unsigned failures;

static void check(bool result, const char *name)
{
	checks++;
	if (!result) {
		fprintf(stderr, "FAIL: %s\n", name);
		failures++;
	}
}

static void frame_tests(void)
{
	const uint8_t client[6] = { 0x52, 0x54, 0, 0x12, 0x34, 0x56 };
	const uint8_t server[6] = { 0x52, 0x55, 0x0a, 0, 2, 2 };
	const uint8_t source[4] = { 10, 0, 2, 2 };
	const uint8_t destination[4] = { 255, 255, 255, 255 };
	const uint8_t zero_octet_destination[4] = { 192, 168, 0, 15 };
	const uint8_t second_zero_octet_destination[4] = { 10, 0, 0, 15 };
	const uint8_t data[4] = { 1, 2, 3, 4 };
	uint8_t frame[128], peer[6];
	const uint8_t *payload = NULL;
	size_t length = 0, payload_length = 0;
	check(efi_net_dhcp_frame_build(frame, sizeof(frame), server, client,
				       source, destination, 67, 68, data,
				       sizeof(data), &length),
	      "build DHCP reply Ethernet IPv4 UDP frame");
	check(efi_net_dhcp_frame_parse(frame, length, client, &payload,
			       &payload_length, peer, false) &&
		      payload_length == sizeof(data) && !memcmp(payload, data, sizeof(data)) &&
		      !memcmp(peer, server, sizeof(peer)),
	      "parse DHCP reply and source MAC");
	frame[40] = 0;
	frame[41] = 0;
	check(efi_net_dhcp_frame_parse(frame, length, client, &payload,
			       &payload_length, peer, false),
	      "accept a DHCP reply with no UDP checksum");
	frame[41] = 1;
	frame[length - 1] ^= 1;
	check(!efi_net_dhcp_frame_parse(frame, length, client, &payload,
			       &payload_length, peer, false),
	      "reject a damaged DHCP reply with a zero checksum high byte");
	check(efi_net_dhcp_frame_build(frame, sizeof(frame), server, client,
				       source, zero_octet_destination, 67, 68, data,
				       sizeof(data), &length) &&
		      efi_net_dhcp_frame_parse(frame, length, client, &payload,
					       &payload_length, peer, false),
		      "parse DHCP reply with zero octets in its IPv4 destination");
	check(efi_net_dhcp_frame_build(frame, sizeof(frame), server, client,
				       source, second_zero_octet_destination, 67, 68, data,
				       sizeof(data), &length) &&
		      efi_net_dhcp_frame_parse(frame, length, client, &payload,
					       &payload_length, peer, false),
		      "parse DHCP reply to a 10.0.0.x address");
	for (size_t count = 0; count < length; count++)
		check(!efi_net_dhcp_frame_parse(frame, count, client, &payload,
							&payload_length, peer, false),
		      "reject truncated DHCP link frame");
	frame[23] ^= 1;
	check(!efi_net_dhcp_frame_parse(frame, length, client, &payload,
						&payload_length, peer, false),
	      "reject corrupted IP header");
	frame[23] ^= 1;
	frame[length - 1] ^= 1;
	check(!efi_net_dhcp_frame_parse(frame, length, client, &payload,
						&payload_length, peer, false),
	      "reject corrupted UDP checksum");
	frame[length - 1] ^= 1;
	frame[20] = 0x20;
	check(!efi_net_dhcp_frame_parse(frame, length, client, &payload,
						&payload_length, peer, false),
	      "reject fragmented DHCP IP frame");
	frame[20] = 0x45;
	frame[36] = 0;
	check(!efi_net_dhcp_frame_parse(frame, length, client, &payload,
						&payload_length, peer, false),
	      "reject DHCP frame with wrong source port");
}

static void dhcp_tests(void)
{
	uint8_t packet[280] = { 0 };
	const uint8_t mac[6] = { 0x52, 0x54, 0, 0x12, 0x34, 0x56 };
	efi_net_dhcp_reply reply;
	packet[0] = 2;
	packet[1] = 1;
	packet[2] = 6;
	packet[4] = 0x12;
	packet[5] = 0x34;
	packet[6] = 0x56;
	packet[7] = 0x78;
	packet[16] = 10;
	packet[19] = 15;
	memcpy(packet + 28, mac, 6);
	packet[236] = 99;
	packet[237] = 130;
	packet[238] = 83;
	packet[239] = 99;
	packet[240] = 53;
	packet[241] = 1;
	packet[242] = 2;
	packet[243] = 54;
	packet[244] = 4;
	packet[245] = 10;
	packet[248] = 2;
	packet[249] = 1;
	packet[250] = 4;
	packet[251] = 255;
	packet[252] = 255;
	packet[253] = 255;
	packet[254] = 0;
	packet[255] = 255;
	check(efi_net_dhcp_parse(packet, 256, 0x12345678, mac, &reply),
	      "valid DHCP offer");
	uint8_t oversized[2006] = { 0 };
	memcpy(oversized, packet, 256);
	oversized[242] = 5;
	check(!efi_net_dhcp_parse(oversized, 1025, 0x12345678, mac, &reply),
	      "reject 1025-byte ACK with padding after END");
	check(!efi_net_dhcp_parse(oversized, sizeof(oversized), 0x12345678, mac,
				  &reply),
	      "reject 2006-byte ACK with padding after END");
	packet[242] = 5;
	packet[12] = 10;
	packet[15] = 15;
	packet[16] = 0;
	packet[19] = 0;
	check(efi_net_dhcp_parse(packet, 256, 0x12345678, mac, &reply) &&
		      reply.address[0] == 10 && reply.address[3] == 15,
	      "DHCP renewal ACK may identify address through ciaddr");
	packet[242] = 2;
	packet[12] = 0;
	packet[15] = 0;
	packet[16] = 10;
	packet[19] = 15;
	packet[255] = 58;
	packet[256] = 3;
	packet[257] = 0;
	packet[258] = 1;
	packet[259] = 2;
	packet[260] = 255;
	check(!efi_net_dhcp_parse(packet, 261, 0x12345678, mac, &reply),
	      "DHCP rejects malformed renewal option");
	const uint8_t timers[] = { 51, 4,  0,  0, 0, 100, 58, 4,  0,  0,
				   0,  50, 59, 4, 0, 0,	  0,  80, 255 };
	memcpy(packet + 255, timers, sizeof(timers));
	check(efi_net_dhcp_parse(packet, 255 + sizeof(timers), 0x12345678, mac,
				 &reply) &&
		      reply.renew_seconds == 50 && reply.rebind_seconds == 80,
	      "DHCP accepts ordered lease timers");
	uint64_t renew_ms = 0, rebind_ms = 0;
	efi_net_dhcp_reply short_lease = { .lease_seconds = 1 };
	check(efi_net_dhcp_timers(&short_lease, &renew_ms, &rebind_ms) &&
		      renew_ms == 500 && rebind_ms == 875,
	      "DHCP short lease renews and rebinds before expiration");
	packet[272] = 40;
	check(!efi_net_dhcp_parse(packet, 255 + sizeof(timers), 0x12345678, mac,
				  &reply),
	      "DHCP rejects rebind before renewal");
	packet[255] = 255;
	packet[3] = 1;
	check(efi_net_dhcp_parse(packet, 256, 0x12345678, mac, &reply),
	      "relayed DHCP offer");
	packet[3] = 0;
	packet[249] = 255;
	check(!efi_net_dhcp_parse(packet, 250, 0x12345678, mac, &reply),
	      "DHCP offer requires subnet mask");
	packet[242] = 5;
	check(!efi_net_dhcp_parse(packet, 250, 0x12345678, mac, &reply),
	      "DHCP ACK requires subnet mask");
	packet[242] = 2;
	packet[249] = 1;
	packet[251] = 0;
	packet[252] = 0;
	packet[253] = 0;
	check(!efi_net_dhcp_parse(packet, 256, 0x12345678, mac, &reply),
	      "DHCP offer rejects zero subnet mask");
	packet[251] = 255;
	packet[252] = 255;
	packet[253] = 255;
	packet[19] = 255;
	check(!efi_net_dhcp_parse(packet, 256, 0x12345678, mac, &reply),
	      "DHCP rejects subnet broadcast address");
	packet[19] = 15;
	for (size_t length = 0; length < 256; length++)
		check(!efi_net_dhcp_parse(packet, length, 0x12345678, mac,
					  &reply),
		      "truncated DHCP offer");
	packet[244] = 5;
	check(!efi_net_dhcp_parse(packet, 249, 0x12345678, mac, &reply),
	      "DHCP option overrun");
	packet[244] = 4;
	packet[255] = 53;
	packet[256] = 1;
	packet[257] = 5;
	packet[258] = 255;
	check(!efi_net_dhcp_parse(packet, 259, 0x12345678, mac, &reply),
	      "duplicate DHCP message type");
	packet[255] = 255;
	packet[4] ^= 1;
	check(!efi_net_dhcp_parse(packet, 256, 0x12345678, mac, &reply),
	      "wrong DHCP transaction");
	packet[4] ^= 1;
	packet[28] ^= 1;
	check(!efi_net_dhcp_parse(packet, 256, 0x12345678, mac, &reply),
	      "wrong DHCP hardware address");
	packet[28] ^= 1;
	packet[240] = 52;
	packet[241] = 1;
	packet[242] = 1;
	check(!efi_net_dhcp_parse(packet, 250, 0x12345678, mac, &reply),
	      "unsupported DHCP overload");
	packet[240] = 53;
	packet[242] = 2;
	packet[243] = 51;
	packet[244] = 3;
	check(!efi_net_dhcp_parse(packet, 250, 0x12345678, mac, &reply),
	      "invalid DHCP lease size");
	packet[243] = 54;
	packet[244] = 4;
	packet[245] = 0;
	packet[246] = 0;
	packet[247] = 0;
	packet[248] = 0;
	check(!efi_net_dhcp_parse(packet, 250, 0x12345678, mac, &reply),
	      "unspecified DHCP server");
	packet[245] = 10;
	packet[248] = 2;
	packet[16] = 224;
	check(!efi_net_dhcp_parse(packet, 250, 0x12345678, mac, &reply),
	      "multicast DHCP offered address");
	packet[16] = 10;
	packet[10] = 0;
	packet[11] = 1;
	check(!efi_net_dhcp_parse(packet, 250, 0x12345678, mac, &reply),
	      "DHCP reserved flag");
}

static void dns_tests(void)
{
	uint8_t packet[] = {
		0x12, 0x34, 0x81, 0x80, 0,    1,   0,	1,   0,	  0,
		0,    0,    3,	  'w',	'w',  'w', 7,	'e', 'x', 'a',
		'm',  'p',  'l',  'e',	3,    'c', 'o', 'm', 0,	  0,
		1,    0,    1,	  0xc0, 0x0c, 0,   1,	0,   1,	  0,
		0,    0,    60,	  0,	4,    1,   2,	3,   4,
	};
	uint8_t address[4];
	check(efi_net_dns_parse(packet, sizeof(packet), 0x1234,
				"www.example.com", address),
	      "valid DNS answer");
	check(!memcmp(address, "\1\2\3\4", 4), "DNS answer address");
	packet[45] = 127;
	check(!efi_net_dns_parse(packet, sizeof(packet), 0x1234,
				 "www.example.com", address),
	      "DNS rejects loopback A record");
	packet[45] = 0;
	packet[46] = 0;
	packet[47] = 0;
	packet[48] = 0;
	check(!efi_net_dns_parse(packet, sizeof(packet), 0x1234,
				 "www.example.com", address),
	      "DNS rejects unspecified A record");
	packet[45] = 1;
	packet[46] = 2;
	packet[47] = 3;
	packet[48] = 4;
	for (size_t length = 0; length < sizeof(packet); length++)
		check(!efi_net_dns_parse(packet, length, 0x1234,
					 "www.example.com", address),
		      "truncated DNS answer");
	check(!efi_net_dns_parse(packet, sizeof(packet), 0x1235,
				 "www.example.com", address),
	      "wrong DNS transaction");
	check(!efi_net_dns_parse(packet, sizeof(packet), 0x1234,
				 "evil.example.com", address),
	      "wrong DNS question");
	packet[33] = 0xc0;
	packet[34] = 33;
	check(!efi_net_dns_parse(packet, sizeof(packet), 0x1234,
				 "www.example.com", address),
	      "DNS compression loop");
	packet[34] = 0xff;
	check(!efi_net_dns_parse(packet, sizeof(packet), 0x1234,
				 "www.example.com", address),
	      "DNS compression outside packet");
	packet[34] = 12;
	packet[44] = 5;
	check(!efi_net_dns_parse(packet, sizeof(packet), 0x1234,
				 "www.example.com", address),
	      "DNS RDATA length overrun");
	packet[44] = 4;
	packet[2] |= 0x02;
	check(!efi_net_dns_parse(packet, sizeof(packet), 0x1234,
				 "www.example.com", address),
	      "DNS truncated flag");
	packet[2] &= (uint8_t)~0x02U;
	uint8_t extra[sizeof(packet) + 14];
	memcpy(extra, packet, sizeof(packet));
	extra[7] = 2;
	size_t offset = sizeof(packet);
	const uint8_t cname[] = { 0xc0, 0x0c, 0,  5, 0, 1,    0,
				  0,	0,    60, 0, 2, 0xc0, 0 };
	memcpy(extra + offset, cname, sizeof(cname));
	extra[offset + 13] = (uint8_t)(offset + 12);
	check(!efi_net_dns_parse(extra, sizeof(extra), 0x1234,
				 "www.example.com", address),
	      "DNS CNAME compression loop");
	const uint8_t alias[] = {
		0x12, 0x34, 0x81, 0x80, 0,    1,   0,	2,   0,	  0,
		0,    0,    3,	  'w',	'w',  'w', 7,	'e', 'x', 'a',
		'm',  'p',  'l',  'e',	3,    'c', 'o', 'm', 0,	  0,
		1,    0,    1,	  0xc0, 0x0c, 0,   5,	0,   1,	  0,
		0,    0,    60,	  0,	8,    5,   'a', 'l', 'i', 'a',
		's',  0xc0, 0x10, 0xc0, 0x2d, 0,   1,	0,   1,	  0,
		0,    0,    60,	  0,	4,    5,   6,	7,   8,
	};
	check(efi_net_dns_parse(alias, sizeof(alias), 0x1234, "www.example.com",
				address) &&
		      !memcmp(address, "\5\6\7\10", 4),
	      "DNS CNAME chain resolves A record");
	uint8_t loop[sizeof(alias)];
	memcpy(loop, alias, sizeof(loop));
	loop[55] = 0;
	loop[56] = 5;
	loop[63] = 0;
	loop[64] = 2;
	loop[65] = 0xc0;
	loop[66] = 0x0c;
	check(!efi_net_dns_parse(loop, 67, 0x1234, "www.example.com", address),
	      "DNS rejects CNAME cycle");
	uint8_t nxdomain[33];
	memcpy(nxdomain, packet, sizeof(nxdomain));
	nxdomain[3] = 0x83;
	nxdomain[7] = 0;
	check(efi_net_dns_parse(nxdomain, sizeof(nxdomain), 0x1234,
				"www.example.com", address) == 2,
	      "DNS NXDOMAIN completes as not found");
	nxdomain[32] = 2;
	check(!efi_net_dns_parse(nxdomain, sizeof(nxdomain), 0x1234,
				 "www.example.com", address),
	      "DNS NXDOMAIN rejects wrong question class");
}

static void random_tests(void)
{
	uint8_t packet[512], address[4], mac[6] = { 0 };
	efi_net_dhcp_reply reply;
	uint32_t state = 0x98671a53;
	for (size_t round = 0; round < 4096; round++) {
		for (size_t index = 0; index < sizeof(packet); index++) {
			state = state * 1664525U + 1013904223U;
			packet[index] = (uint8_t)(state >> 24);
		}
		size_t length = round % sizeof(packet);
		(void)efi_net_dhcp_parse(packet, length, state, mac, &reply);
		(void)efi_net_dns_parse(packet, length, (uint16_t)state,
					"a.example", address);
	}
	check(true, "deterministic malformed packet corpus");
}

static void build_tests(void)
{
	uint8_t data[512], mac[6] = { 0x52, 0x54, 0, 0x12, 0x34, 0x56 };
	uint8_t server[4] = { 10, 0, 2, 2 }, address[4] = { 10, 0, 2, 15 };
	size_t length = 0;
	check(efi_net_dhcp_build(data, sizeof(data), 0x12345678, mac, 1, NULL,
				 NULL, &length),
	      "build DHCP discover");
	check(length >= 244 && data[0] == 1 && data[4] == 0x12 &&
		      data[7] == 0x78 && data[240] == 53 && data[242] == 1 &&
		      data[length - 1] == 255,
	      "DHCP discover fields");
	check(efi_net_dhcp_build(data, sizeof(data), 0x12345678, mac, 3,
				 address, server, &length),
	      "build DHCP request");
	check(!efi_net_dhcp_build(data, 240, 0x12345678, mac, 1, NULL, NULL,
				  &length),
	      "short DHCP output");
	check(!efi_net_dhcp_build(data, sizeof(data), 0, mac, 3, NULL, server,
				  &length),
	      "DHCP request needs address");
	check(efi_net_dhcp_build_lease(data, sizeof(data), 0x12345678, mac, 3,
				       address, server, false, &length) &&
		      !memcmp(data + 12, address, 4) && data[10] == 0 &&
		      data[242] == 3 && data[243] != 50 && data[243] != 54,
	      "DHCP renewal request uses ciaddr without selection options");
	check(efi_net_dhcp_build_lease(data, sizeof(data), 0x12345678, mac, 7,
				       address, server, false, &length) &&
		      !memcmp(data + 12, address, 4) && data[242] == 7 &&
		      data[243] == 54,
	      "DHCP release uses ciaddr and server identifier");
	check(efi_net_dns_build(data, sizeof(data), 0x1234, "www.example.com",
				&length),
	      "build DNS query");
	check(length == 33 && data[0] == 0x12 && data[1] == 0x34 &&
		      data[12] == 3 && data[32] == 1,
	      "DNS query fields");
	check(!efi_net_dns_build(data, 32, 0, "www.example.com", &length),
	      "short DNS output");
	check(!efi_net_dns_build(data, sizeof(data), 0, "a..example", &length),
	      "empty DNS label");
	check(!efi_net_dns_build(data, sizeof(data), 0, ".example", &length),
	      "leading dot DNS label");
}

int main(void)
{
	frame_tests();
	dhcp_tests();
	dns_tests();
	random_tests();
	build_tests();
	printf("EFI network packet host tests: %u checks, %u failures\n",
	       checks, failures);
	return failures ? 1 : 0;
}

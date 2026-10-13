/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _LINUX_IPV6_H
#define _LINUX_IPV6_H
#include<stdint.h>
#include<netinet/in.h>

#define IPV6_MIN_MTU 1280

struct in6_ifreq{
	struct in6_addr ifr6_addr;
	uint32_t ifr6_prefixlen;
	int ifr6_ifindex;
};

struct ipv6_rt_hdr{
	uint8_t nexthdr;
	uint8_t hdrlen;
	uint8_t type;
	uint8_t segments_left;
};

struct ipv6_opt_hdr{
	uint8_t nexthdr;
	uint8_t hdrlen;
}__attribute__((packed));

#define ipv6_destopt_hdr ipv6_opt_hdr
#define ipv6_hopopt_hdr ipv6_opt_hdr

/* Linux-compatible fixed IPv6 header layout. */
struct ipv6hdr{
#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	uint8_t priority:4;
	uint8_t version:4;
#else
	uint8_t version:4;
	uint8_t priority:4;
#endif
	uint8_t flow_lbl[3];
	uint16_t payload_len;
	uint8_t nexthdr;
	uint8_t hop_limit;
	struct in6_addr saddr;
	struct in6_addr daddr;
};

static_assert(sizeof(struct ipv6hdr)==40,"IPv6 header ABI size");

#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _NET_IF_ARP_H
#define _NET_IF_ARP_H
#include<net/if.h>

#define ARPHRD_NETROM   0
#define ARPHRD_ETHER    1
#define ARPHRD_CAN      280
#define ARPHRD_LOOPBACK 772
#define ARPHRD_NONE     0xfffe

#define ARPOP_REQUEST  1
#define ARPOP_REPLY    2
#define ARPOP_RREQUEST 3
#define ARPOP_RREPLY   4

struct arpreq{
	struct sockaddr arp_pa;
	struct sockaddr arp_ha;
	int arp_flags;
	struct sockaddr arp_netmask;
	char arp_dev[IFNAMSIZ];
};

#define ATF_COM         0x02
#define ATF_PERM        0x04
#define ATF_PUBL        0x08
#define ATF_USETRAILERS 0x10
#define ATF_NETMASK     0x20
#define ATF_DONTPUB     0x40

struct arphdr{
	uint16_t ar_hrd;
	uint16_t ar_pro;
	uint8_t ar_hln;
	uint8_t ar_pln;
	uint16_t ar_op;
};

#endif

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_ETHERNET_H
#define _KERNEL_ETHERNET_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

struct net_device;
struct net_packet_info;
struct net_gro;
struct pci_dev;

typedef struct ethernet_header{
	uint8_t destination[6];
	uint8_t source[6];
	uint16_t protocol;
}__attribute__((packed))ethernet_header;

extern bool ethernet_address_valid(const uint8_t address[6]);
extern bool ethernet_address_broadcast(const uint8_t address[6]);
extern void ethernet_random_address(uint8_t address[6]);
extern int ethernet_boot_address(const struct pci_dev*pci,uint8_t address[6]);
extern int ethernet_xmit(
	struct net_device*dev,const uint8_t destination[6],uint16_t protocol,
	const void*payload,size_t length
);
extern int ethernet_xmit_from(
	struct net_device*dev,const uint8_t destination[6],uint16_t protocol,
	const void*payload,size_t length,void*origin
);
extern int ethernet_receive(
	struct net_device*dev,const void*frame,size_t length
);
extern int ethernet_receive_info(
	struct net_device*dev,const void*frame,size_t length,
	const struct net_packet_info*info
);
extern int ethernet_gro_receive(
	struct net_gro*gro,struct net_device*dev,const void*frame,size_t length
);
// network/link/vlan.c: the vlan made on lower for id vid, held, NULL for none
extern struct net_device*ethernet_vlan_device(struct net_device*lower,uint16_t vid);
/*
 * network/link/port.c: a frame that came in on a port of a bridge or a
 * bond, handed to it: true, *r its status; false when dev is no port
 */
extern bool ethernet_port_receive(
	struct net_device*dev,const void*frame,size_t length,
	const struct net_packet_info*info,int*r
);

#endif

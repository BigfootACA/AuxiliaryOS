/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_NET_GRO_H
#define _KERNEL_NET_GRO_H
#include<kernel/net/netdevice.h>

#define NET_GRO_FLOWS 8U
#define NET_GRO_SEGMENTS 64U

struct net_gro_entry;
typedef struct net_gro{
	struct net_gro_entry*flows[NET_GRO_FLOWS];
}net_gro;

/* One serialized RX poll owns the context and flushes it before returning. */
extern int net_gro_receive(
	net_gro*gro,net_device*dev,uint16_t protocol,const void*packet,
	size_t length,const net_packet_info*info
);
extern void net_gro_flush(net_gro*gro);
#endif

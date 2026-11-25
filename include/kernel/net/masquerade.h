/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NET_MASQUERADE_H
#define _KERNEL_NET_MASQUERADE_H
#include<defines.h>
#include<kernel/net/netdevice.h>
#include<netinet/in.h>

extern int ipv4_masquerade_start(net_device*lan,net_device*wan,uint32_t gateway,unsigned prefix,uint64_t owner);
extern void ipv4_masquerade_stop(uint64_t owner);
extern void ipv4_masquerade_device_removed(net_device*dev);
extern void ipv4_masquerade_address_removed(net_device*dev,uint32_t address);
extern bool ipv4_masquerade_link_active(net_device*dev);
extern bool ipv4_masquerade_port_reserved(uint8_t protocol,in_port_t port);

/* The transport lock serializes port reservation with socket binding. */
extern spinlock tcp_table_lock,udp_table_lock;
extern bool tcp_port_in_use_locked(in_port_t port);
extern bool udp_port_in_use_locked(in_port_t port);
#endif

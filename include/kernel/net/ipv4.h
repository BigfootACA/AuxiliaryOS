/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_IPV4_H
#define _KERNEL_IPV4_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<net/if.h>
#include<kernel/net/netdevice.h>

struct mm_struct;
struct socket;

#define IPV4_ROUTE_MAX 128
#define IPV4_ADDRESS_MAX 64
#define IPV4_ARP_MAX 128

typedef struct ipv4_address_info{
	char name[IFNAMSIZ];
	uint32_t ifindex;
	uint32_t address;
	uint32_t destination;
	uint32_t netmask;
	uint32_t broadcast;
	uint8_t prefix_length;
}ipv4_address_info;

typedef struct ipv4_route_info{
	char name[IFNAMSIZ];
	uint32_t ifindex;
	uint32_t destination;
	uint32_t gateway;
	uint32_t netmask;
	uint32_t source;
	uint32_t metric;
	unsigned priority;
	uint32_t mtu;
	uint16_t flags;
	bool connected;
}ipv4_route_info;

typedef struct ipv4_arp_info{
	char name[IFNAMSIZ];
	uint32_t ifindex;
	uint32_t address;
	uint8_t hardware[6];
	uint16_t hardware_type;
	uint16_t flags;
}ipv4_arp_info;

extern uint16_t internet_checksum(const void*data,size_t length);
extern int ipv4_address_set(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast
);
extern int ipv4_address_add(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast
);
extern int ipv4_address_update_primary(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast
);
extern int ipv4_address_update_destination(
	net_device*dev,uint32_t destination
);
extern int ipv4_address_claim(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast,
	uint64_t owner
);
extern int ipv4_address_update_owned(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast,
	uint64_t owner
);
extern int ipv4_address_delete(net_device*dev,uint32_t address);
extern int ipv4_address_delete_owned(
	net_device*dev,uint32_t address,uint64_t owner
);
extern int ipv4_address_get(net_device*dev,ipv4_address_info*info);
extern int ipv4_address_get_exact(
	net_device*dev,uint32_t address,ipv4_address_info*info
);
extern bool ipv4_address_is_local(uint32_t address);
extern bool ipv4_address_on_device(net_device*dev,uint32_t address);
extern bool ipv4_address_owned(
	net_device*dev,uint32_t address,uint64_t owner
);
extern void ipv4_device_cleanup(net_device*dev);
extern int ipv4_address_snapshot(
	ipv4_address_info*out,size_t capacity,size_t*written,size_t*total
);
extern bool ipv4_address_usable(uint32_t address,unsigned prefix);

extern int ipv4_route_add(const ipv4_route_info*route);
extern int ipv4_route_add_owned(
	const ipv4_route_info*route,uint64_t owner
);
extern int ipv4_route_delete(const ipv4_route_info*route);
extern int ipv4_route_delete_owned(
	const ipv4_route_info*route,uint64_t owner
);
extern int ipv4_route_snapshot(
	ipv4_route_info*out,size_t capacity,size_t*written,size_t*total
);
extern int ipv4_route_resolve(
	uint32_t destination,uint32_t bound_ifindex,
	net_device**device,uint32_t*source,uint32_t*next_hop
);
extern int ipv4_route_query(uint32_t destination,uint32_t bound_ifindex,
	ipv4_route_info*info);

extern int ipv4_arp_set(
	net_device*dev,uint32_t address,const uint8_t hardware[6],uint16_t flags
);
extern int ipv4_arp_delete(net_device*dev,uint32_t address);
extern int ipv4_arp_lookup(
	net_device*dev,uint32_t address,uint8_t hardware[6],uint16_t*flags
);
extern int ipv4_arp_snapshot(
	ipv4_arp_info*out,size_t capacity,size_t*written,size_t*total
);
extern void ipv4_arp_flush_device(net_device*dev);
extern int ipv4_arp_request(net_device*dev,uint32_t source,uint32_t target);
extern int ipv4_arp_resolve(
	net_device*dev,uint32_t source,uint32_t address,
	uint8_t hardware[6],bool nonblock
);
extern int ipv4_arp_queue_packet(
	net_device*dev,uint32_t source,uint32_t address,
	const void*packet,size_t length
);

extern int ipv4_output(
	uint8_t protocol,uint32_t source,uint32_t destination,
	const void*payload,size_t length,uint8_t ttl,uint32_t bound_ifindex,
	bool nonblock
);
extern int ipv4_ioctl(
	struct socket*sock,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
);

#endif

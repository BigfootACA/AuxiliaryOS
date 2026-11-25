/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_IPV6_H
#define _KERNEL_IPV6_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<net/if.h>
#include<netinet/in.h>
#include<kernel/net/netdevice.h>

struct mm_struct;
struct socket;

#define IPV6_ADDRESS_MAX 128
#define IPV6_ROUTE_MAX 128
#define IPV6_NEIGHBOR_MAX 128
#define IPV6_DNS_MAX 32

#define IPV6_LIFETIME_FOREVER UINT32_MAX

#define IPV6_ADDRESS_F_PERMANENT 0x00000001U
#define IPV6_ADDRESS_F_AUTOCONF  0x00000002U
#define IPV6_ADDRESS_F_DADFAILED 0x00000008U
#define IPV6_ADDRESS_F_DUPLICATE IPV6_ADDRESS_F_DADFAILED
#define IPV6_ADDRESS_F_DEPRECATED 0x00000020U
#define IPV6_ADDRESS_F_TENTATIVE 0x00000040U

#define IPV6_NEIGHBOR_F_COMPLETE  0x0001U
#define IPV6_NEIGHBOR_F_PERMANENT 0x0002U

typedef struct ipv6_address_info{
	char name[IFNAMSIZ];
	uint32_t ifindex;
	struct in6_addr address;
	uint8_t prefix_length;
	uint32_t flags;
	/* Remaining lifetimes in seconds, or IPV6_LIFETIME_FOREVER. */
	uint32_t valid_lifetime;
	uint32_t preferred_lifetime;
}ipv6_address_info;

typedef struct ipv6_route_info{
	char name[IFNAMSIZ];
	uint32_t ifindex;
	struct in6_addr destination;
	struct in6_addr gateway;
	struct in6_addr source;
	uint8_t prefix_length;
	uint32_t metric;
	unsigned priority;
	uint32_t mtu;
	uint32_t flags;
	uint32_t refcount;
	/* Remaining lifetime in seconds, or IPV6_LIFETIME_FOREVER. */
	uint32_t lifetime;
	bool connected;
}ipv6_route_info;

typedef struct ipv6_neighbor_info{
	char name[IFNAMSIZ];
	uint32_t ifindex;
	struct in6_addr address;
	uint8_t hardware[6];
	uint16_t flags;
}ipv6_neighbor_info;

typedef struct ipv6_dns_info{
	char name[IFNAMSIZ];
	uint32_t ifindex;
	struct in6_addr server;
	/* Remaining lifetime in seconds, or IPV6_LIFETIME_FOREVER. */
	uint32_t lifetime;
}ipv6_dns_info;

typedef struct ipv6_interface_view{
	ipv6_address_info*addresses;
	size_t address_capacity,address_count;
	ipv6_route_info*routes;
	size_t route_capacity,route_count;
	struct in6_addr*dns;
	size_t dns_capacity,dns_count;
	uint32_t incarnation;
	uint32_t dad_transmits;
	bool automatic;
}ipv6_interface_view;

/*
 * Read one device without initializing or changing the IPv6 configuration.
 * NULL lists are ignored; counts include any entries beyond capacity.
 */
extern int ipv6_interface_read(net_device*dev,ipv6_interface_view*view);

extern bool ipv6_address_equal(
	const struct in6_addr*first,const struct in6_addr*second
);
extern bool ipv6_address_unspecified(const struct in6_addr*address);
extern bool ipv6_address_linklocal(const struct in6_addr*address);
extern bool ipv6_address_multicast(const struct in6_addr*address);
extern bool ipv6_prefix_match(
	const struct in6_addr*address,const struct in6_addr*prefix,
	uint8_t prefix_length
);

extern int ipv6_address_add(
	net_device*dev,const struct in6_addr*address,uint8_t prefix_length,
	uint32_t flags
);
extern int ipv6_address_add_owned(
	net_device*dev,const struct in6_addr*address,uint8_t prefix_length,
	uint32_t flags,uint64_t owner,uint64_t preferred_until_ms,
	uint64_t valid_until_ms
);
extern int ipv6_address_delete(
	net_device*dev,const struct in6_addr*address
);
extern int ipv6_address_delete_owned(
	net_device*dev,const struct in6_addr*address,uint64_t owner
);
extern int ipv6_address_get(net_device*dev,ipv6_address_info*info);
extern int ipv6_address_get_exact(
	net_device*dev,const struct in6_addr*address,ipv6_address_info*info
);
extern bool ipv6_address_is_local(const struct in6_addr*address);
extern bool ipv6_address_on_device(
	net_device*dev,const struct in6_addr*address
);
extern int ipv6_address_snapshot(
	ipv6_address_info*out,size_t capacity,size_t*written,size_t*total
);
extern int ipv6_link_local_ensure(net_device*dev);

extern int ipv6_route_add(const ipv6_route_info*route);
extern int ipv6_route_delete(const ipv6_route_info*route);
extern int ipv6_route_add_owned(
	const ipv6_route_info*route,uint64_t owner,uint64_t valid_until_ms
);
extern int ipv6_route_delete_owned(
	const ipv6_route_info*route,uint64_t owner
);
extern int ipv6_interface_policy_set(
	net_device*dev,bool accept_ra,bool autoconf,bool accept_ra_default,
	uint32_t metric,unsigned priority
);
extern int ipv6_route_snapshot(
	ipv6_route_info*out,size_t capacity,size_t*written,size_t*total
);
extern int ipv6_route_resolve(
	const struct in6_addr*destination,uint32_t bound_ifindex,
	net_device**device,struct in6_addr*source,struct in6_addr*next_hop
);
extern int ipv6_route_query(const struct in6_addr*destination,
	uint32_t bound_ifindex,ipv6_route_info*info);

extern int ipv6_neighbor_set(
	net_device*dev,const struct in6_addr*address,
	const uint8_t hardware[6],uint16_t flags
);
extern int ipv6_neighbor_delete(
	net_device*dev,const struct in6_addr*address
);
extern int ipv6_neighbor_lookup(
	net_device*dev,const struct in6_addr*address,
	uint8_t hardware[6],uint16_t*flags
);
extern int ipv6_neighbor_snapshot(
	ipv6_neighbor_info*out,size_t capacity,size_t*written,size_t*total
);
extern int ipv6_dns_snapshot(
	ipv6_dns_info*out,size_t capacity,size_t*written,size_t*total
);
extern void ipv6_device_cleanup(net_device*dev);

extern int ipv6_output(
	uint8_t protocol,const struct in6_addr*source,
	const struct in6_addr*destination,const void*payload,size_t length,
	uint8_t hop_limit,uint32_t bound_ifindex,bool nonblock
);
extern int ipv6_ioctl(
	struct socket*sock,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
);

#endif

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_NETWORK_IPV4_PRIVATE_H
#define _KERNEL_NETWORK_IPV4_PRIVATE_H
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<netinet/ip.h>
#include<kernel/core/atomic.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>

#define IPV4_HEADER_LENGTH 20U
#define IPV4_SOCKET_BUFFER (64U*1024U)
#define IPV4_SOCKET_RECORD_MAX 256U
#define IPV4_SOCKET_MAX 1024U
#define IPV4_FRAGMENT_TIMEOUT_MS 30000U
#define IPV4_FRAGMENT_QUEUE_MAX 64U
#define IPV4_FRAGMENT_PER_SOURCE_MAX 4U
#define IPV4_FRAGMENT_PER_QUEUE_MAX 64U
#define IPV4_FRAGMENT_TOTAL_MAX 1024U
#define IPV4_FRAGMENT_MEMORY_MAX (1024U*1024U)
#define IPV4_MASQUERADE_FLOW_MAX 256U
#define IPV4_MASQUERADE_CLIENT_FLOW_MAX (IPV4_MASQUERADE_FLOW_MAX/4U)

typedef struct ipv4_address_entry{
	struct ipv4_address_entry*next;
	net_device*dev;
	uint32_t address;
	uint32_t destination;
	uint32_t netmask;
	uint32_t broadcast;
	uint64_t owner;
}ipv4_address_entry;

typedef struct ipv4_route_entry{
	struct ipv4_route_entry*next;
	net_device*dev;
	uint32_t destination;
	uint32_t gateway;
	uint32_t netmask;
	uint32_t source;
	uint32_t metric;
	unsigned priority;
	uint32_t mtu;
	uint16_t flags;
	uint64_t owner;
}ipv4_route_entry;

typedef struct ipv4_route_result{
	net_device*device;
	uint32_t source;
	uint32_t next_hop;
	uint32_t mtu;
	uint16_t flags;
}ipv4_route_result;

typedef struct inet_endpoint inet_endpoint;
typedef struct ipv4_fragment_piece ipv4_fragment_piece;
typedef struct ipv4_fragment_queue ipv4_fragment_queue;

struct ipv4_fragment_piece{
	ipv4_fragment_piece*next;
	size_t offset;
	size_t length;
	uint8_t data[];
};

struct ipv4_fragment_queue{
	ipv4_fragment_queue*next;
	ipv4_fragment_piece*pieces;
	net_device*dev;
	uint32_t source;
	uint32_t destination;
	uint16_t identification;
	uint8_t protocol;
	uint8_t*prefix;
	uint64_t expires_at_ms;
	size_t prefix_length;
	size_t received;
	size_t total_length;
	size_t fragment_count;
	size_t charge;
	bool have_first;
	bool have_last;
	bool accounted;
};

typedef struct inet_packet{
	list node;
	size_t length;
	uint32_t source;
	uint32_t local;
	uint32_t ifindex;
	uint8_t tos;
	uint8_t ttl;
	uint8_t data[];
}inet_packet;

struct inet_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex receive_lock;
	wait_queue read_wait;
	list_queue receive;
	inet_endpoint*next;
	socket*owner;
	size_t queued_bytes;
	size_t queued_records;
	uint32_t local;
	uint32_t peer;
	bool recv_pktinfo;
	bool recv_ttl;
	bool recv_tos;
	int type;
	int protocol;
	uint8_t ttl;
	bool connected;
	bool broadcast;
	bool dont_route;
	bool closed;
};

struct sockaddr_in;

extern spinlock ipv4_config_lock;
extern ipv4_address_entry*ipv4_addresses;
extern ipv4_route_entry*ipv4_routes;
extern size_t ipv4_address_count;
extern size_t ipv4_route_count;
extern spinlock ipv4_fragment_lock;
extern ipv4_fragment_queue*ipv4_fragments;
extern size_t ipv4_fragment_queue_count;
extern size_t ipv4_fragment_count;
extern size_t ipv4_fragment_memory;

extern bool ipv4_mask_valid(uint32_t netmask,uint8_t*prefix);
extern uint8_t ipv4_prefix_length(uint32_t netmask);
extern void ipv4_address_fill(const ipv4_address_entry*entry,ipv4_address_info*info);
extern ipv4_address_entry*ipv4_address_for_target_locked(net_device*dev,uint32_t target);
extern net_device*ipv4_route_infer_device(uint32_t target,bool reject);
extern bool ipv4_route_add_same(const ipv4_route_entry*entry,const ipv4_route_entry*candidate);
extern bool ipv4_route_delete_matches(const ipv4_route_entry*entry,const ipv4_route_info*route);
extern int ipv4_cleanup_register(void);
extern void ipv4_fragment_expire(uint64_t now);
extern void ipv4_fragment_device_cleanup(net_device*dev);
extern int ipv4_fragment_reassemble(
	net_device*dev,const void*packet,const struct iphdr*header,
	size_t header_length,const void*data,size_t data_length,
	size_t offset,bool more,uint8_t**out,size_t*out_length
);

extern int ipv4_route_lookup(uint32_t destination,uint32_t bound_ifindex,bool dont_route,ipv4_route_result*result);
extern bool ipv4_destination_unicast_local(uint32_t destination);
extern bool ipv4_destination_broadcast(net_device*dev,uint32_t destination);
extern uint32_t ipv4_device_primary_address(net_device*dev);
extern bool ipv4_destination_input_local(net_device*dev,uint32_t destination);
extern int ipv4_link_output(
	net_device*dev,uint32_t source,uint32_t destination,uint32_t next_hop,
	const void*packet,size_t length,bool nonblock,bool multicast_loop
);
extern int ipv4_masquerade_input(
	net_device*dev,const struct iphdr*ip,const void*data,size_t length,
	const net_packet_info*info,bool local
);
extern bool ipv4_source_on_device(net_device*dev,uint32_t source);
extern int ipv4_output_ex(
	uint8_t protocol,uint32_t source,uint32_t destination,
	const void*payload,size_t length,uint8_t ttl,uint32_t bound_ifindex,
	bool nonblock,bool allow_broadcast,bool dont_route
);
extern int ipv4_output_ex_loop(
	uint8_t protocol,uint32_t source,uint32_t destination,
	const void*payload,size_t length,uint8_t ttl,uint32_t bound_ifindex,
	bool nonblock,bool allow_broadcast,bool dont_route,bool multicast_loop
);
extern int ipv4_output_flow_loop(
	const inet_flow*flow,uint8_t protocol,const void*payload,size_t length,
	uint8_t ttl,bool nonblock,bool allow_broadcast,bool dont_route,
	bool multicast_loop
);

extern int ipv4_backend_register(void);
extern int ipv4_input_register(void);
extern void inet_packet_free(inet_packet*packet);
extern void inet_endpoint_put(inet_endpoint*endpoint);
extern inet_endpoint*inet_endpoint_new(int type,int protocol);
extern void inet_endpoint_remove(inet_endpoint*endpoint);
extern int ipv4_raw_address_parse(const socket_address*address,bool allow_unspec,struct sockaddr_in*out);
extern void ipv4_raw_address_store(socket_address*address,uint32_t value);
extern int inet_release(socket*sock);
extern int inet_bind(socket*sock,const socket_address*address);
extern int inet_connect(socket*sock,const socket_address*address,int flags);
extern int inet_getname(socket*sock,socket_address*address,bool peer);

#endif

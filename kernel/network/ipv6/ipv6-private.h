/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_NETWORK_IPV6_PRIVATE_H
#define _KERNEL_NETWORK_IPV6_PRIVATE_H
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<linux/if_ether.h>
#include<linux/ipv6.h>
#include<kernel/core/atomic.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>

#define IPV6_HEADER_LENGTH 40U
#define IPV6_RAW_BUFFER (64U*1024U)
#define IPV6_RAW_RECORD_MAX 256U
#define IPV6_RAW_SOCKET_MAX 64U
#define IPV6_NDP_RETRIES 3U
#define IPV6_NDP_RETRANS_MS 1000U
#define IPV6_NDP_RESOLUTION_MAX 64U
#define IPV6_NDP_PENDING_PER_NEIGHBOR 16U
#define IPV6_NDP_PENDING_TOTAL_MAX 256U
#define IPV6_DAD_TRANSMITS 1U
#define IPV6_DAD_RETRANS_MS 1000U
#define IPV6_RS_TRANSMITS 3U
#define IPV6_RS_INTERVAL_MS 4000U
#define IPV6_INTERFACE_MAX 128U
#define IPV6_MAINTENANCE_ACTION_MAX 32U
#define IPV6_INFINITE_DEADLINE UINT64_MAX
#define IPV6_FRAGMENT_TIMEOUT_MS 30000U
#define IPV6_FRAGMENT_QUEUE_MAX 64U
#define IPV6_FRAGMENT_PER_SOURCE_MAX 4U
#define IPV6_FRAGMENT_PER_QUEUE_MAX 64U
#define IPV6_FRAGMENT_TOTAL_MAX 1024U
#define IPV6_FRAGMENT_MEMORY_MAX (1024U*1024U)
#define IPV6_PMTU_MAX 128U
#define IPV6_PMTU_LIFETIME_MS (10U*60U*1000U)

typedef struct ipv6_address_entry ipv6_address_entry;
typedef struct ipv6_route_entry ipv6_route_entry;
typedef struct ipv6_neighbor_entry ipv6_neighbor_entry;
typedef struct ipv6_pending_packet ipv6_pending_packet;
typedef struct ipv6_resolution ipv6_resolution;
typedef struct ipv6_raw_endpoint ipv6_raw_endpoint;
typedef struct ipv6_interface_entry ipv6_interface_entry;
typedef struct ipv6_dns_entry ipv6_dns_entry;
typedef struct ipv6_fragment_piece ipv6_fragment_piece;
typedef struct ipv6_fragment_queue ipv6_fragment_queue;
typedef struct ipv6_pmtu_entry ipv6_pmtu_entry;
typedef struct ipv6_raw_packet ipv6_raw_packet;

typedef struct ipv6_fragment_header{
	uint8_t next_header;
	uint8_t reserved;
	uint16_t offset_flags;
	uint32_t identification;
}__attribute__((packed))ipv6_fragment_header;

struct ipv6_address_entry{
	ipv6_address_entry*next;
	net_device*dev;
	uint64_t owner;
	struct in6_addr address;
	uint8_t prefix_length;
	uint32_t flags;
	uint64_t valid_until_ms;
	uint64_t preferred_until_ms;
	uint64_t dad_next_ms;
	unsigned dad_probes;
	bool onlink;
};

struct ipv6_route_entry{
	ipv6_route_entry*next;
	net_device*dev;
	uint64_t owner;
	struct in6_addr destination;
	struct in6_addr gateway;
	struct in6_addr source;
	uint8_t prefix_length;
	uint32_t metric;
	unsigned priority;
	uint8_t router_preference;
	uint32_t mtu;
	uint32_t flags;
	uint32_t refcount;
	uint64_t expires_at_ms;
};

struct ipv6_interface_entry{
	ipv6_interface_entry*next;
	net_device*dev;
	uint64_t next_rs_ms;
	unsigned rs_probes;
	uint8_t hop_limit;
	uint32_t mtu;
	uint32_t default_metric;
	unsigned default_priority;
	bool default_metric_set;
	bool ra_received;
	bool accept_ra;
	bool autoconf;
	bool accept_ra_default;
};

struct ipv6_dns_entry{
	ipv6_dns_entry*next;
	net_device*dev;
	struct in6_addr server;
	struct in6_addr router;
	uint64_t expires_at_ms;
};

struct ipv6_pmtu_entry{
	ipv6_pmtu_entry*next;
	net_device*dev;
	struct in6_addr destination;
	uint32_t mtu;
	uint64_t expires_at_ms;
};

struct ipv6_neighbor_entry{
	ipv6_neighbor_entry*next;
	net_device*dev;
	struct in6_addr address;
	uint8_t hardware[ETH_ALEN];
	uint16_t flags;
};

struct ipv6_pending_packet{
	ipv6_pending_packet*next;
	uint8_t*packet;
	size_t length;
};

struct ipv6_resolution{
	ipv6_resolution*next;
	net_device*dev;
	struct in6_addr source;
	struct in6_addr address;
	ipv6_pending_packet*head;
	ipv6_pending_packet*tail;
	size_t count;
	uint64_t next_retry_ms;
	unsigned retries;
};

struct ipv6_fragment_piece{
	ipv6_fragment_piece*next;
	size_t offset;
	size_t length;
	uint8_t data[];
};

struct ipv6_fragment_queue{
	ipv6_fragment_queue*next;
	ipv6_fragment_piece*pieces;
	net_device*dev;
	struct in6_addr source;
	struct in6_addr destination;
	uint32_t identification;
	uint64_t expires_at_ms;
	size_t prefix_length;
	size_t next_header_offset;
	size_t received;
	size_t total_length;
	size_t fragment_count;
	size_t charge;
	uint8_t next_header;
	uint8_t*prefix;
	bool have_last;
	bool accounted;
};

struct ipv6_raw_packet{
	list node;
	struct in6_addr source;
	struct in6_addr destination;
	uint32_t ifindex;
	uint8_t hop_limit;
	size_t length;
	uint8_t data[];
};

struct ipv6_raw_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex receive_lock;
	wait_queue read_wait;
	list_queue receive;
	ipv6_raw_endpoint*next;
	socket*owner;
	size_t queued_bytes;
	size_t queued_records;
	struct in6_addr local;
	struct in6_addr peer;
	uint32_t local_ifindex;
	uint32_t peer_ifindex;
	int type;
	int protocol;
	int checksum_offset;
	uint8_t hop_limit;
	int hop_limit_cmsg;
	int pktinfo_cmsg;
	struct icmp6_filter filter;
	bool connected;
	bool closed;
};

typedef struct ipv6_route_result{
	net_device*device;
	struct in6_addr source;
	struct in6_addr next_hop;
	uint32_t mtu;
	uint32_t flags;
}ipv6_route_result;

extern spinlock ipv6_config_lock;
extern ipv6_address_entry*ipv6_addresses;
extern ipv6_route_entry*ipv6_routes;
extern ipv6_interface_entry*ipv6_interfaces;
extern ipv6_dns_entry*ipv6_dns_servers;
extern ipv6_pmtu_entry*ipv6_pmtus;
extern size_t ipv6_address_count;
extern size_t ipv6_route_count;
extern size_t ipv6_interface_count;
extern size_t ipv6_dns_count;
extern size_t ipv6_pmtu_count;

extern spinlock ipv6_neighbor_lock;
extern ipv6_neighbor_entry*ipv6_neighbors;
extern ipv6_resolution*ipv6_resolutions;
extern size_t ipv6_neighbor_count;
extern size_t ipv6_resolution_count;
extern size_t ipv6_pending_count;
struct delayed_work;
extern struct delayed_work ipv6_maintenance_work;
extern void ipv6_maintenance_schedule(uint64_t deadline);

extern spinlock ipv6_fragment_lock;
extern ipv6_fragment_queue*ipv6_fragments;
extern size_t ipv6_fragment_queue_count;
extern size_t ipv6_fragment_count;
extern size_t ipv6_fragment_memory;

extern spinlock ipv6_raw_lock;
extern ipv6_raw_endpoint*ipv6_raw_sockets;
extern size_t ipv6_raw_socket_count;
extern const socket_operations ipv6_raw_operations;
extern const inet_network_ops ipv6_inet_ops;
extern net_packet_handler ipv6_packet_handler;

extern uint64_t ipv6_now_ms(void);
extern uint64_t ipv6_lifetime_deadline(uint64_t now,uint32_t seconds);
extern bool ipv6_deadline_expired(uint64_t deadline,uint64_t now);
extern uint32_t ipv6_lifetime_remaining(uint64_t deadline,uint64_t now);
extern bool ipv6_address_entry_usable(const ipv6_address_entry*entry,uint64_t now);
extern bool ipv6_address_loopback(const struct in6_addr*address);
extern bool ipv6_source_on_device(net_device*dev,const struct in6_addr*source);
extern uint8_t ipv6_multicast_scope(const struct in6_addr*address);
extern void ipv6_prefix_apply(struct in6_addr*out,const struct in6_addr*address,uint8_t prefix_length);
extern bool ipv6_prefix_canonical(const struct in6_addr*address,uint8_t prefix_length);
extern bool ipv6_address_all_nodes(const struct in6_addr*address);
extern bool ipv6_address_link_all_nodes(const struct in6_addr*address);
extern void ipv6_solicited_node(struct in6_addr*out,const struct in6_addr*address);
extern bool ipv6_solicited_node_for_device(net_device*dev,const struct in6_addr*address);
extern int ipv6_interface_ensure(net_device*dev);
extern ipv6_interface_entry*ipv6_interface_find_locked(net_device*dev);
extern ipv6_address_entry*ipv6_address_find_locked(net_device*dev,const struct in6_addr*address);
extern ipv6_address_entry*ipv6_source_for_target_locked(net_device*dev,const struct in6_addr*target);
extern void ipv6_address_fill(const ipv6_address_entry*entry,ipv6_address_info*info);
extern void ipv6_route_clear_source_locked(net_device*dev,const struct in6_addr*address);
extern ipv6_pmtu_entry*ipv6_pmtu_find_locked(net_device*dev,const struct in6_addr*destination,uint64_t now);
extern void ipv6_pmtu_entries_free(ipv6_pmtu_entry*entries);
extern void ipv6_pmtu_expire(uint64_t now);
extern int ipv6_route_lookup(
	const struct in6_addr*destination,uint32_t bound_ifindex,bool dont_route,
	ipv6_route_result*result
);
extern int ipv6_pmtu_update(
	const struct in6_addr*source,const struct in6_addr*destination,
	uint32_t advertised,uint32_t*effective,uint32_t*ifindex
);
extern int ipv6_pmtu_update_lifetime(
	const struct in6_addr*source,const struct in6_addr*destination,
	uint32_t advertised,uint64_t lifetime,uint32_t*effective,uint32_t*ifindex
);
extern int ipv6_neighbor_lookup_internal(
	net_device*dev,const struct in6_addr*address,uint8_t hardware[ETH_ALEN],
	uint16_t*flags
);
extern bool ipv6_neighbor_learn(net_device*dev,const struct in6_addr*address,const uint8_t hardware[ETH_ALEN]);
extern ipv6_neighbor_entry*ipv6_neighbor_find_locked(net_device*dev,const struct in6_addr*address);
extern void ipv6_neighbor_entry_free(ipv6_neighbor_entry*entry);
extern void ipv6_pending_flush(net_device*dev,const struct in6_addr*address);
extern uint16_t ipv6_checksum(
	const struct in6_addr*source,const struct in6_addr*destination,
	uint8_t protocol,const void*payload,size_t length
);
extern uint32_t ipv6_read_be32(const void*source);
extern int ipv6_packet_create(
	uint8_t protocol,const struct in6_addr*source,const struct in6_addr*destination,
	const void*payload,size_t length,uint8_t hop_limit,uint8_t**out,size_t*total
);
extern int ipv6_packet_create_ex(
	uint8_t protocol,const struct in6_addr*source,const struct in6_addr*destination,
	const void*payload,size_t length,uint8_t hop_limit,uint8_t traffic_class,
	uint8_t**out,size_t*total
);
extern void ipv6_multicast_hardware(uint8_t hardware[ETH_ALEN],const struct in6_addr*address);
extern void ipv6_pending_packet_free(ipv6_pending_packet*pending);
extern void ipv6_resolution_free(ipv6_resolution*resolution);
extern void ipv6_resolution_xmit(ipv6_resolution*resolution,const uint8_t hardware[ETH_ALEN]);
extern void ipv6_pending_discard_device(net_device*dev);
extern int ipv6_output_ex(
	uint8_t protocol,const struct in6_addr*source,const struct in6_addr*destination,
	const void*payload,size_t length,uint8_t hop_limit,uint32_t bound_ifindex,
	bool nonblock,bool dont_route
);
extern int ipv6_output_ex_loop(
	uint8_t protocol,const struct in6_addr*source,const struct in6_addr*destination,
	const void*payload,size_t length,uint8_t hop_limit,uint32_t bound_ifindex,
	bool nonblock,bool dont_route,bool multicast_loop
);
extern int ipv6_output_flow_loop(
	const inet_flow*flow,uint8_t protocol,const void*payload,size_t length,
	uint8_t hop_limit,bool nonblock,bool dont_route,bool multicast_loop
);
extern int ipv6_ndp_send_request(net_device*dev,const struct in6_addr*source,const struct in6_addr*target);
extern int ipv6_ndp_send_router_solicitation(net_device*dev,const struct in6_addr*source);
extern bool ipv6_dad_mark_duplicate(net_device*dev,const struct in6_addr*address);
extern bool ipv6_address_tentative_on_device(net_device*dev,const struct in6_addr*address);
extern uint64_t ipv6_fragment_expire(uint64_t now);
extern void ipv6_config_maintenance(void);
extern uint64_t ipv6_config_next_deadline(void);
extern int ipv6_ndp_input(
	net_device*dev,const struct ipv6hdr*ip,const void*packet,size_t length,
	const net_packet_info*packet_info
);
extern struct in6_addr ipv6_device_source(net_device*dev,const struct in6_addr*target);
extern int ipv6_slaac_address_update(
	net_device*dev,const struct in6_addr*prefix,uint8_t prefix_length,
	bool onlink,uint32_t valid_lifetime,uint32_t preferred_lifetime
);
extern ipv6_route_entry*ipv6_addrconf_route_find_locked(
	net_device*dev,const struct in6_addr*destination,uint8_t prefix_length,
	const struct in6_addr*gateway,uint32_t required_flags
);
extern int ipv6_prefix_route_update(
	net_device*dev,const struct in6_addr*prefix,uint8_t prefix_length,
	bool onlink,uint32_t valid_lifetime,uint32_t mtu
);
extern int ipv6_ra_input(
	net_device*dev,const struct ipv6hdr*ip,const void*payload,size_t length,
	const net_packet_info*packet_info
);
extern bool ipv6_destination_input_local(net_device*dev,const struct in6_addr*destination);
extern int ipv6_icmp_output_flow(
	inet_flow*flow,const void*payload,size_t length,
	uint8_t hop_limit,bool nonblock,bool dont_route
);
extern int ipv6_fragment_reassemble(
	net_device*dev,const void*packet,const struct ipv6hdr*header,
	size_t fragment_offset,size_t next_header_offset,
	const ipv6_fragment_header*fragment,const void*data,size_t data_length,
	size_t offset,bool more,uint8_t**out,size_t*length,size_t*boundary
);
extern void ipv6_fragment_queue_destroy(ipv6_fragment_queue*queue);
extern int ipv6_extension_header(
	uint8_t protocol,const uint8_t*header,size_t available,
	size_t*length,uint8_t*next
);
extern int ipv6_packet_too_big_input(
	net_device*dev,const struct ipv6hdr*outer,const void*payload,size_t length
);
extern int ipv6_icmp_transport_error(
	net_device*dev,const struct ipv6hdr*outer,const void*payload,size_t length
);
extern void ipv6_raw_deliver(
	net_device*dev,const struct ipv6hdr*header,uint8_t protocol,
	const void*payload,size_t length
);
extern ipv6_raw_endpoint*ipv6_raw_get(ipv6_raw_endpoint*endpoint);
extern void ipv6_raw_packet_free(ipv6_raw_packet*packet);
extern void ipv6_raw_put(ipv6_raw_endpoint*endpoint);
extern ipv6_raw_endpoint*ipv6_raw_new(socket*owner,int protocol);
extern void ipv6_raw_remove(ipv6_raw_endpoint*endpoint);
extern int ipv6_raw_address_parse(const socket_address*address,bool allow_unspec,struct sockaddr_in6*out);
extern void ipv6_raw_address_store(socket_address*address,const struct in6_addr*value,uint32_t ifindex);
extern int ipv6_raw_release(socket*sock);
extern int ipv6_raw_set_bound_ifindex(socket*sock,uint32_t ifindex);
extern int ipv6_raw_bind(socket*sock,const socket_address*address);
extern int ipv6_raw_connect(socket*sock,const socket_address*address,int flags);
extern int ipv6_raw_getname(socket*sock,socket_address*address,bool peer);
extern int ipv6_inet_parse_address(const socket_address*address,bool allow_unspec,inet_endpoint_address*out);
extern void ipv6_inet_store_address(socket_address*address,const inet_endpoint_address*endpoint);
extern bool ipv6_inet_address_is_local(const inet_address*address,uint32_t ifindex);
extern bool ipv6_inet_address_is_multicast(const inet_address*address);
extern bool ipv6_inet_address_is_broadcast(const inet_address*address,uint32_t ifindex);

#endif

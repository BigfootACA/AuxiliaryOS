/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_NETWORK_UDP_PRIVATE_H
#define _KERNEL_NETWORK_UDP_PRIVATE_H
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<sys/socket.h>
#include<kernel/core/atomic.h>
#include<kernel/net/inet.h>
#include<kernel/net/socket.h>
#include<kernel/task/poll.h>
#include<kernel/task/sync.h>

#define UDP_HASH_SIZE 256U
#define UDP_EPHEMERAL_FIRST 32768U
#define UDP_EPHEMERAL_LAST 60999U
#define UDP_RECEIVE_BUFFER (212U*1024U)
#define UDP_SEND_BUFFER (212U*1024U)
#define UDP_BUFFER_MIN 4096U
#define UDP_BUFFER_MAX (4U*1024U*1024U)
#define UDP_RECORD_MAX 1024U
#define UDP_DATAGRAM_MAX UINT16_MAX
#define UDP_MULTICAST_MAX 20U

typedef struct udp_endpoint udp_endpoint;
typedef struct udp_membership udp_membership;

typedef struct udp_send_options{
	inet_address source;
	uint32_t ifindex;
	uint8_t hop_limit;
	bool source_set;
	bool hop_limit_set;
}udp_send_options;

typedef struct udp_packet{
	list node;
	inet_flow flow;
	inet_address local_address;
	size_t length;
	uint8_t hop_limit;
	uint8_t data[];
}udp_packet;

struct udp_membership{
	udp_membership*next;
	net_device*dev;
	inet_address group;
};

struct udp_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex state_lock;
	mutex receive_lock;
#ifdef CONFIG_FULL_SELFTEST
	uint16_t test_ephemeral_first;
	uint16_t test_ephemeral_attempts;
#endif
	wait_queue read_wait;
	list_queue receive;
	void(*data_ready)(void*);
	void*data_ready_arg;
	udp_endpoint*hash_next;
	udp_endpoint*registry_next;
	socket*owner;
	inet_flow flow;
	inet_address bind_address;
	inet_address source_address;
	uint64_t reuse_group;
	uint32_t bind_ifindex;
	size_t queued_bytes;
	size_t queued_records;
	unsigned drops;
	size_t receive_limit;
	size_t send_limit;
	uint8_t hop_limit;
	uint8_t multicast_hop_limit;
	uint32_t multicast_ifindex_v4;
	uint32_t multicast_ifindex_v6;
	udp_membership*memberships;
	unsigned int multicast_memberships;
	bool bound;
	bool explicit_port;
	bool connected_autobind;
	bool connected;
	bool broadcast;
	bool reuse_address;
	bool reuse_port;
	bool no_check;
	bool no_check6_tx;
	bool no_check6_rx;
	bool dont_route;
	bool multicast_loop;
	bool recv_pktinfo;
	bool recv_hop_limit;
	bool v6_only;
	bool read_shutdown;
	bool write_shutdown;
	bool closed;
};

extern spinlock udp_table_lock;
extern udp_endpoint*udp_table[UDP_HASH_SIZE];
extern udp_endpoint*udp_registry;

extern unsigned udp_port_hash(in_port_t port);
extern uint32_t udp_endpoint_owner_ifindex(const udp_endpoint*endpoint);
extern int udp_ifindex_merge(uint32_t first,uint32_t second,uint32_t*out);
extern int udp_endpoint_ifindex_locked(const udp_endpoint*endpoint,uint32_t*out);
extern bool udp_address_overlap(const inet_address*first,const inet_address*second);
extern bool udp_binding_ipv4_address(const inet_address*address,bool v6_only,inet_address*ipv4);
extern bool udp_binding_ipv6_address(const inet_address*address,inet_address*ipv6);
extern bool udp_binding_overlap(
	const inet_address*first,bool first_v6_only,
	const inet_address*second,bool second_v6_only
);
extern bool udp_binding_wire_address(const udp_endpoint*endpoint,sa_family_t family,inet_address*out);
extern int udp_flow_normalize_locked(const udp_endpoint*endpoint,inet_flow*flow);
extern uint32_t udp_flow_hash(const inet_flow*flow,uint32_t ifindex);
extern udp_endpoint*udp_endpoint_get(udp_endpoint*endpoint);
extern void udp_packet_free(udp_packet*packet);
extern void udp_endpoint_put(udp_endpoint*endpoint);
extern udp_endpoint*udp_endpoint_new(socket*owner);
extern bool udp_bind_conflict_locked(
	udp_endpoint*endpoint,const inet_address*address,in_port_t port,
	uint32_t ifindex
);
extern void udp_reuseport_attach_locked(udp_endpoint*endpoint);
extern bool udp_reuseport_uid_equal(
	const udp_endpoint*first,const udp_endpoint*second
);
extern int udp_reuse_port_set(udp_endpoint*endpoint,bool enable);
extern void udp_bind_source_select(const inet_address*address,uint32_t ifindex,inet_address*out);
extern int udp_bind_port_locked(
	udp_endpoint*endpoint,const inet_address*address,in_port_t requested,
	uint32_t bind_ifindex,uint32_t effective_ifindex
);
extern void udp_table_remove_locked(udp_endpoint*endpoint);
extern int udp_autobind(udp_endpoint*endpoint,uint32_t ifindex);
extern int udp_packet_enqueue(
	udp_endpoint*endpoint,const inet_flow*flow,const inet_address*local_address,
	uint8_t hop_limit,const void*data,size_t length
);
extern int udp_release(socket*sock);
extern int udp_multicast_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
);
extern int udp_multicast_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
);
extern int udp_multicast_notifier_register(void);
extern int udp_multicast_membership(
	socket*sock,const socket_buffer*value,bool add
);
extern bool udp_endpoint_multicast_match_locked(
	const udp_endpoint*endpoint,net_device*dev,const inet_address*group
);
extern int udp_set_bound_ifindex(socket*sock,uint32_t ifindex);
extern int udp_bind(socket*sock,const socket_address*address);
extern int udp_connect(socket*sock,const socket_address*address,int flags);
extern int udp_getname(socket*sock,socket_address*address,bool peer);
extern int udp_transport_error(const inet_flow*flow,const inet_transport_error_info*info);
extern int udp_sendmsg(socket*sock,socket_message*message,size_t*sent);
extern int udp_recvmsg(socket*sock,socket_message*message,size_t*received);
extern uint32_t udp_poll(socket*sock,poll_table*table);
extern int udp_option_read_int(const socket_buffer*value,int*out);
extern int udp_option_read_hop_limit(const socket_buffer*value,int*out);
extern int udp_option_write_int(socket_buffer*value,socklen_t*length,int number);
extern size_t udp_buffer_size(int requested);

#endif

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Address-family-independent Internet transport glue.
 */

#ifndef _KERNEL_INET_H
#define _KERNEL_INET_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<netinet/in.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>

typedef struct inet_address inet_address;
typedef struct inet_endpoint_address inet_endpoint_address;
typedef struct inet_flow inet_flow;
typedef struct inet_route inet_route;
typedef struct inet_packet_info inet_packet_info;
typedef struct inet_transport_error_info inet_transport_error_info;
typedef struct inet_network_ops inet_network_ops;
typedef struct inet_transport_protocol inet_transport_protocol;

struct inet_address{
	sa_family_t family;
	union{
		/* IPv4 addresses are stored in network byte order. */
		uint32_t v4;
		/* IPv6 addresses retain their on-wire byte order. */
		uint8_t v6[16];
	}addr;
};

struct inet_endpoint_address{
	inet_address address;
	/* Transport ports are kept in network byte order. */
	in_port_t port;
	/* IPv6 sin6_flowinfo, retained in network byte order; zero for IPv4. */
	uint32_t flowinfo;
	/* Also carries the scope interface for scoped IPv6 addresses. */
	uint32_t ifindex;
};

struct inet_flow{
	inet_endpoint_address local;
	inet_endpoint_address remote;
	/* Per-socket network-layer output attributes, when output_options is set. */
	uint8_t tos;
	uint8_t traffic_class;
	uint8_t pmtudisc;
	bool output_options;
};

struct inet_route{
	/* Maximum complete network-layer packet size on the selected path. */
	size_t path_mtu;
	/* Maximum L4 segment, including its TCP/UDP header but excluding L3. */
	size_t transport_mtu;
};

struct inet_packet_info{
	net_device*dev;
	inet_address source;
	inet_address destination;
	/* Local unicast address selected on the receiving interface. */
	inet_address local_address;
	uint32_t ifindex;
	uint8_t hop_limit;
	bool broadcast;
	bool multicast;
	bool checksum_validated;
	uint16_t gro_size;
};

struct inet_transport_error_info{
	int error;
	uint8_t type;
	uint8_t code;
	uint32_t ifindex;
	/* Complete network-layer path MTU when supplied by the network layer. */
	size_t path_mtu;
	/* Quoted transport header and payload, which may be truncated. */
	const void*payload;
	size_t length;
};

struct inet_network_ops{
	sa_family_t family;
	int(*parse_address)(
		const socket_address*address,bool allow_unspec,
		inet_endpoint_address*out
	);
	void(*store_address)(
		socket_address*address,const inet_endpoint_address*endpoint
	);
	bool(*is_local)(const inet_address*address,uint32_t ifindex);
	bool(*is_multicast)(const inet_address*address);
	bool(*is_broadcast)(const inet_address*address,uint32_t ifindex);
	int(*route)(inet_flow*flow,inet_route*route,bool dont_route);
	int(*checksum)(
		const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
		uint16_t*out
	);
	/* output may synchronously re-enter receive through a loopback device. */
	int(*output)(
		const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
		uint8_t hop_limit,bool nonblock,bool allow_broadcast,bool dont_route,
		bool multicast_loop
	);
	int(*ioctl)(
		socket*sock,uint64_t action,uint64_t value,struct mm_struct*mm,
		intn_t*result
	);
};

struct inet_transport_protocol{
	int type;
	int protocol;
	bool default_protocol;
	int(*create)(socket*sock,int protocol);
	int(*receive)(
		const inet_packet_info*info,const void*payload,size_t length
	);
	int(*error)(
		const inet_flow*flow,const inet_transport_error_info*info
	);
	inet_transport_protocol*next;
	unsigned active;
	bool registered;
};

static inline void inet_address_set_ipv4(inet_address*address,uint32_t value){
	if(!address)return;
	memzero(address,sizeof(*address));
	address->family=AF_INET;
	address->addr.v4=value;
}

static inline void inet_address_set_ipv6(
	inet_address*address,const uint8_t value[16]
){
	if(!address)return;
	memzero(address,sizeof(*address));
	address->family=AF_INET6;
	if(value)memcpy(address->addr.v6,value,sizeof(address->addr.v6));
}

static inline bool inet_address_is_any(const inet_address*address){
	if(!address)return true;
	if(address->family==AF_UNSPEC)return true;
	if(address->family==AF_INET)return address->addr.v4==0;
	if(address->family==AF_INET6){
		uint8_t value=0;
		for(size_t i=0;i<sizeof(address->addr.v6);i++)value|=address->addr.v6[i];
		return value==0;
	}
	return false;
}

static inline bool inet_address_equal(
	const inet_address*first,const inet_address*second
){
	if(!first||!second||first->family!=second->family)return false;
	if(first->family==AF_INET)return first->addr.v4==second->addr.v4;
	if(first->family==AF_INET6)
		return memcmp(first->addr.v6,second->addr.v6,sizeof(first->addr.v6))==0;
	return first->family==AF_UNSPEC;
}

static inline bool inet_address_is_ipv4_mapped(
	const inet_address*address,uint32_t*ipv4
){
	static const uint8_t prefix[12]={
		0,0,0,0,0,0,0,0,0,0,0xff,0xff,
	};
	if(
		!address||address->family!=AF_INET6||
		memcmp(address->addr.v6,prefix,sizeof(prefix))!=0
	)return false;
	if(ipv4)memcpy(ipv4,address->addr.v6+sizeof(prefix),sizeof(*ipv4));
	return true;
}

static inline void inet_address_map_ipv4(
	const inet_address*address,inet_address*mapped
){
	if(!mapped)return;
	inet_address_set_ipv6(mapped,NULL);
	if(!address||address->family!=AF_INET)return;
	mapped->addr.v6[10]=0xff;
	mapped->addr.v6[11]=0xff;
	memcpy(mapped->addr.v6+12,&address->addr.v4,sizeof(address->addr.v4));
}

static inline void inet_endpoint_present(
	sa_family_t family,inet_endpoint_address*endpoint
){
	inet_address mapped;
	if(!endpoint||family!=AF_INET6||endpoint->address.family!=AF_INET)return;
	inet_address_map_ipv4(&endpoint->address,&mapped);
	endpoint->address=mapped;
	/* IPv4-mapped addresses have no IPv6 flow label or scope identifier. */
	endpoint->flowinfo=0;
	endpoint->ifindex=0;
}

static inline void inet_flow_reverse(inet_flow*out,const inet_flow*flow){
	if(!out)return;
	if(!flow){
		memzero(out,sizeof(*out));
		return;
	}
	*out=(inet_flow){.local=flow->remote,.remote=flow->local};
}

extern int inet_network_register(const inet_network_ops*ops);
extern const inet_network_ops*inet_network_get(sa_family_t family);
extern int inet_transport_register(inet_transport_protocol*protocol);
extern int inet_transport_unregister(inet_transport_protocol*protocol);
extern int inet_transport_socket_create(socket*sock,int protocol);
extern int inet_transport_receive(
	uint8_t protocol,const inet_packet_info*info,const void*payload,size_t length
);
extern int inet_transport_error(
	uint8_t protocol,const inet_flow*flow,
	const inet_transport_error_info*info
);

extern int inet_address_parse(
	sa_family_t family,const socket_address*address,bool allow_unspec,
	inet_endpoint_address*out
);
extern void inet_address_store(
	socket_address*address,const inet_endpoint_address*endpoint
);
extern bool inet_address_is_local(
	const inet_address*address,uint32_t ifindex
);
extern bool inet_ifindex_loopback(uint32_t ifindex);
extern bool inet_address_is_multicast(const inet_address*address);
extern bool inet_address_is_broadcast(
	const inet_address*address,uint32_t ifindex
);
extern int inet_flow_route(inet_flow*flow,inet_route*route,bool dont_route);
extern int inet_flow_checksum(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint16_t*out
);
extern int inet_flow_output(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint8_t hop_limit,bool nonblock,bool allow_broadcast,bool dont_route
);
extern int inet_flow_output_loop(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint8_t hop_limit,bool nonblock,bool allow_broadcast,bool dont_route,
	bool multicast_loop
);
extern int inet_socket_ioctl(
	socket*sock,uint64_t action,uint64_t value,struct mm_struct*mm,
	intn_t*result
);

extern uint32_t inet_checksum_partial(
	const void*data,size_t length,uint32_t sum
);
extern uint16_t inet_checksum_finish(uint32_t sum);

#endif

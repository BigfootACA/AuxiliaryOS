/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 INET backend and socket-family registration.
 */

#define TAG "ipv6-backend"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task.h>
#include "ipv6-private.h"

static int ipv6_inet_route(inet_flow*flow,inet_route*out,bool dont_route){
	ipv6_route_result route;
	net_device_info info;
	struct in6_addr source,destination;
	size_t selected_mtu;
	int r;
	if(unlikely(!flow||flow->remote.address.family!=AF_INET6))RET(EDESTADDRREQ);
	memcpy(destination.s6_addr,flow->remote.address.addr.v6,16);
	if(ipv6_address_unspecified(&destination))RET(EDESTADDRREQ);
	if(flow->local.address.family==AF_UNSPEC)inet_address_set_ipv6(&flow->local.address,NULL);
	if(unlikely(flow->local.address.family!=AF_INET6))RET(EAFNOSUPPORT);
	CHKRET(ipv6_route_lookup(&destination,flow->local.ifindex,dont_route,&route));
	memcpy(source.s6_addr,flow->local.address.addr.v6,16);
	if(!ipv6_address_unspecified(&source)){
		if(!ipv6_source_on_device(route.device,&source)){
			r=EADDRNOTAVAIL;
			goto done;
		}
	}else inet_address_set_ipv6(&flow->local.address,route.source.s6_addr);
	flow->local.ifindex=route.device->ifindex;
	if((r=netdev_get_info(route.device,&info))!=0)goto done;
	selected_mtu=route.mtu?MIN((size_t)route.mtu,(size_t)info.mtu):info.mtu;
	if(unlikely(selected_mtu<IPV6_MIN_MTU||selected_mtu<=IPV6_HEADER_LENGTH)){
		r=EMSGSIZE;
		goto done;
	}
	if(out){
		out->path_mtu=selected_mtu;
		out->transport_mtu=MIN(selected_mtu,(size_t)UINT16_MAX)-IPV6_HEADER_LENGTH;
	}
	r=0;
	done:
	netdev_put(route.device);
	if(r)return SETERR(r);
	return 0;
}

static int ipv6_inet_checksum(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint16_t*out
){
	struct in6_addr source,destination;
	if(unlikely(!flow||!out||(!data&&length)))RET(EINVAL);
	*out=0;
	if(unlikely(flow->local.address.family!=AF_INET6||flow->remote.address.family!=AF_INET6))RET(EAFNOSUPPORT);
	if(unlikely(length>UINT32_MAX))RET(EMSGSIZE);
	memcpy(source.s6_addr,flow->local.address.addr.v6,16);
	memcpy(destination.s6_addr,flow->remote.address.addr.v6,16);
	*out=ipv6_checksum(&source,&destination,protocol,data,length);
	return 0;
}

static int ipv6_inet_output(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint8_t hop_limit,bool nonblock,bool allow_broadcast,bool dont_route,
	bool multicast_loop
){
	(void)allow_broadcast;
	if(unlikely(!flow||flow->local.address.family!=AF_INET6||flow->remote.address.family!=AF_INET6))RET(EAFNOSUPPORT);
	return ipv6_output_flow_loop(
		flow,protocol,data,length,hop_limit,nonblock,dont_route,
		multicast_loop
	);
}

const inet_network_ops ipv6_inet_ops={
	.family=AF_INET6,
	.parse_address=ipv6_inet_parse_address,
	.store_address=ipv6_inet_store_address,
	.is_local=ipv6_inet_address_is_local,
	.is_multicast=ipv6_inet_address_is_multicast,
	.is_broadcast=ipv6_inet_address_is_broadcast,
	.route=ipv6_inet_route,
	.checksum=ipv6_inet_checksum,
	.output=ipv6_inet_output,
	.ioctl=ipv6_ioctl,
};

static int inet6_create(socket*sock,int protocol){
	ipv6_raw_endpoint*endpoint;
	if(unlikely(!sock))RET(EINVAL);
	if(sock->type==SOCK_STREAM||(sock->type==SOCK_DGRAM&&protocol!=IPPROTO_ICMPV6))
		return inet_transport_socket_create(sock,protocol);
	if(sock->type==SOCK_RAW||(sock->type==SOCK_DGRAM&&protocol==IPPROTO_ICMPV6)){
		/* usersns: namespace-local; raw sockets belong to the net namespace. */
		if(task_current()&&task_current()->mm&&
			!task_capable(task_current(),NS_CAP_NET_RAW))RET(EPERM);
	}
	if(sock->type==SOCK_DGRAM){
		if(protocol!=IPPROTO_ICMPV6)RET(EPROTONOSUPPORT);
	}else if(sock->type==SOCK_RAW){
		/* Raw IPv6 sockets may select any assigned IP protocol. */
		if(protocol<=IPPROTO_IP)RET(EPROTONOSUPPORT);
	}else RET(ESOCKTNOSUPPORT);
	if(unlikely(!(endpoint=ipv6_raw_new(sock,protocol))))return errno?:ENOMEM;
	sock->private=endpoint;
	sock->protocol=protocol;
	sock->ops=&ipv6_raw_operations;
	return 0;
}

static socket_family inet6_family={
	.family=AF_INET6,
	.create=inet6_create,
};
REGISTER_SOCKET_FAMILY(inet6_family);

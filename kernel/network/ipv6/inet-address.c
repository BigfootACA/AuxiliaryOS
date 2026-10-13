/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 address conversion and INET address predicates.
 */

#define TAG "ipv6-inet-address"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include "ipv6-private.h"

int ipv6_inet_parse_address(const socket_address*address,bool allow_unspec,inet_endpoint_address*out){
	struct sockaddr_in6 in;
	sa_family_t family;
	if(unlikely(!address||!out||address->length<sizeof(family)))RET(EINVAL);
	memzero(out,sizeof(*out));
	memcpy(&family,address->data,sizeof(family));
	if(allow_unspec&&family==AF_UNSPEC){
		out->address.family=AF_UNSPEC;
		return 0;
	}
	if(unlikely(family!=AF_INET6))RET(EAFNOSUPPORT);
	if(unlikely(address->length<sizeof(in)))RET(EINVAL);
	memcpy(&in,address->data,sizeof(in));
	inet_address_set_ipv6(&out->address,in.sin6_addr.s6_addr);
	out->port=in.sin6_port;
	out->flowinfo=in.sin6_flowinfo;
	out->ifindex=in.sin6_scope_id;
	return 0;
}

void ipv6_inet_store_address(socket_address*address,const inet_endpoint_address*endpoint){
	struct sockaddr_in6 in;
	if(!address||!endpoint)return;
	memzero(&in,sizeof(in));
	in.sin6_family=AF_INET6;
	in.sin6_port=endpoint->port;
	in.sin6_flowinfo=endpoint->flowinfo;
	in.sin6_scope_id=endpoint->ifindex;
	if(endpoint->address.family==AF_INET6)memcpy(in.sin6_addr.s6_addr,endpoint->address.addr.v6,16);
	memzero(address,sizeof(*address));
	address->length=sizeof(in);
	memcpy(address->data,&in,sizeof(in));
}

bool ipv6_inet_address_is_local(const inet_address*address,uint32_t ifindex){
	struct in6_addr value;
	net_device*dev;
	bool local;
	if(!address||address->family!=AF_INET6)return false;
	memcpy(value.s6_addr,address->addr.v6,16);
	if(ipv6_address_unspecified(&value))return true;
	if(!ifindex)return ipv6_address_is_local(&value);
	if(!(dev=netdev_get_by_index(ifindex)))return false;
	local=ipv6_address_on_device(dev,&value);
	netdev_put(dev);
	return local;
}

bool ipv6_inet_address_is_multicast(const inet_address*address){
	return address&&address->family==AF_INET6&&address->addr.v6[0]==0xff;
}

bool ipv6_inet_address_is_broadcast(const inet_address*address,uint32_t ifindex){
	(void)address;
	(void)ifindex;
	return false;
}

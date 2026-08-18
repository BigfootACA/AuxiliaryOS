/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * AF_INET6 dual-stack self-test helpers.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<kernel/net/socket.h>
#include"dualstack-selftest-private.h"

void dualstack_address4(socket_address*address,uint32_t ipv4,in_port_t port){
	struct sockaddr_in in={
		.sin_family=AF_INET,
		.sin_port=port,
		.sin_addr={.s_addr=ipv4},
	};
	memzero(address,sizeof(*address));
	address->length=sizeof(in);
	memcpy(address->data,&in,sizeof(in));
}

void dualstack_address6(socket_address*address,const struct in6_addr*ipv6,in_port_t port){
	struct sockaddr_in6 in={
		.sin6_family=AF_INET6,
		.sin6_port=port,
	};
	if(ipv6)in.sin6_addr=*ipv6;
	memzero(address,sizeof(*address));
	address->length=sizeof(in);
	memcpy(address->data,&in,sizeof(in));
}

void dualstack_address_unspec(socket_address*address){
	sa_family_t family=AF_UNSPEC;
	memzero(address,sizeof(*address));
	address->length=sizeof(family);
	memcpy(address->data,&family,sizeof(family));
}

void dualstack_address_mapped(socket_address*address,uint32_t ipv4,in_port_t port){
	struct in6_addr mapped=IN6ADDR_ANY_INIT;
	mapped.s6_addr[10]=0xff,mapped.s6_addr[11]=0xff;
	memcpy(mapped.s6_addr+12,&ipv4,sizeof(ipv4));
	dualstack_address6(address,&mapped,port);
}

in_port_t dualstack_address_port(const socket_address*address){
	sa_family_t family=AF_UNSPEC;
	if(!address||address->length<sizeof(family))return 0;
	memcpy(&family,address->data,sizeof(family));
	if(family==AF_INET&&address->length>=sizeof(struct sockaddr_in)){
		struct sockaddr_in in;
		memcpy(&in,address->data,sizeof(in));
		return in.sin_port;
	}
	if(family==AF_INET6&&address->length>=sizeof(struct sockaddr_in6)){
		struct sockaddr_in6 in;
		memcpy(&in,address->data,sizeof(in));
		return in.sin6_port;
	}
	return 0;
}

bool dualstack_address_is_mapped(const socket_address*address,uint32_t ipv4){
	struct sockaddr_in6 in;
	if(!address||address->length!=sizeof(in))return false;
	memcpy(&in,address->data,sizeof(in));
	return in.sin6_family==AF_INET6&&IN6_IS_ADDR_V4MAPPED(&in.sin6_addr)&&
		!memcmp(in.sin6_addr.s6_addr+12,&ipv4,sizeof(ipv4))&&
		in.sin6_flowinfo==0&&in.sin6_scope_id==0;
}

bool dualstack_mapped_pktinfo_valid(const void*control,size_t length,uint32_t ipv4){
	struct cmsghdr header;
	struct in6_pktinfo info;
	if(!control||length!=CMSG_SPACE(sizeof(info)))return false;
	memcpy(&header,control,sizeof(header));
	if(
		header.cmsg_len!=CMSG_LEN(sizeof(info))||
		header.cmsg_level!=SOL_IPV6||header.cmsg_type!=IPV6_PKTINFO
	)return false;
	memcpy(
		&info,(const uint8_t*)control+CMSG_ALIGN(sizeof(header)),sizeof(info)
	);
	return IN6_IS_ADDR_V4MAPPED(&info.ipi6_addr)&&
		!memcmp(info.ipi6_addr.s6_addr+12,&ipv4,sizeof(ipv4));
}

int dualstack_v6only_set(socket*sock,int enabled){
	socket_buffer value={
		.address=(uintn_t)&enabled,
		.length=sizeof(enabled),
	};
	return socket_setsockopt(sock,SOL_IPV6,IPV6_V6ONLY,&value);
}

int dualstack_v6only_get(socket*sock,int*enabled){
	socket_buffer value={
		.address=(uintn_t)enabled,
		.length=sizeof(*enabled),
	};
	socklen_t length=sizeof(*enabled);
	int r=socket_getsockopt(
		sock,SOL_IPV6,IPV6_V6ONLY,&value,&length
	);
	if(r)return r;
	return length==sizeof(*enabled)?0:EIO;
}

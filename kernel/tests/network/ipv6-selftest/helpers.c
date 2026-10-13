/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<linux/if_ether.h>
#include<linux/ipv6.h>
#include<kernel/net/inet.h>
#include<kernel/net/netdevice.h>
#include"ipv6-selftest-private.h"

typedef struct ipv6_test_fragment_header{
	uint8_t next_header;
	uint8_t reserved;
	uint16_t offset_flags;
	uint32_t identification;
}__attribute__((packed))ipv6_test_fragment_header;

static int ipv6_test_xmit(net_device*dev,const void*packet,size_t length){
	(void)packet;(void)length;
	((ipv6_test_netdev_state*)netdev_priv(dev))->transmitted++;
	return 0;
}

const net_device_ops ipv6_test_netdev_ops={
	.start_xmit=ipv6_test_xmit,
};

uint16_t ipv6_test_protocol_checksum(
	const struct in6_addr*source,const struct in6_addr*destination,uint8_t protocol,const void*data,size_t length
){
	struct ipv6_test_pseudo_header{
		struct in6_addr source;
		struct in6_addr destination;
		uint32_t length;
		uint8_t zero[3];
		uint8_t next_header;
	}__attribute__((packed))pseudo={
		.source=*source,
		.destination=*destination,
		.length=htonl((uint32_t)length),
		.next_header=protocol,
	};
	uint32_t sum=inet_checksum_partial(&pseudo,sizeof(pseudo),0);
	return inet_checksum_finish(inet_checksum_partial(data,length,sum));
}

uint16_t ipv6_test_checksum(const struct in6_addr*source,const struct in6_addr*destination,const void*data,size_t length){
	return ipv6_test_protocol_checksum(source,destination,IPPROTO_ICMPV6,data,length);
}

int ipv6_test_fragment_receive(
	net_device*dev,const struct in6_addr*source,const struct in6_addr*destination,uint32_t identification,
	uint8_t protocol,size_t offset,bool more,const void*data,size_t length
){
	struct ipv6hdr*ip;
	ipv6_test_fragment_header*fragment;
	uint8_t*packet;
	size_t total=sizeof(*ip)+sizeof(*fragment)+length;
	int r;
	if(unlikely(!dev||!source||!destination||(!data&&length)||offset>0xfff8U||(offset&7U)||length>UINT16_MAX-sizeof(*fragment)))RET(EINVAL);
	packet=zalloc(total);
	if(unlikely(!packet))RET(ENOMEM);
	ip=(struct ipv6hdr*)packet;
	fragment=(ipv6_test_fragment_header*)(packet+sizeof(*ip));
	ip->version=6;
	ip->payload_len=htons((uint16_t)(sizeof(*fragment)+length));
	ip->nexthdr=IPPROTO_FRAGMENT,ip->hop_limit=64;
	ip->saddr=*source,ip->daddr=*destination;
	fragment->next_header=protocol;
	fragment->offset_flags=htons((uint16_t)offset|(more?1U:0U));
	fragment->identification=htonl(identification);
	if(length)memcpy(packet+sizeof(*ip)+sizeof(*fragment),data,length);
	r=netdev_receive(dev,ETH_P_IPV6,packet,total);
	free(packet);
	return r;
}

void ipv6_test_store_be32(void*destination,uint32_t value){
	value=htonl(value);
	memcpy(destination,&value,sizeof(value));
}

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 checksum, packet construction, and link-layer address helpers.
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
#include<linux/if_ether.h>
#include<linux/ipv6.h>
#include<kernel/net/inet.h>
#include "ipv6-private.h"

uint16_t ipv6_checksum(
	const struct in6_addr*source,const struct in6_addr*destination,
	uint8_t protocol,const void*data,size_t length
){
	struct ipv6_pseudo_header{
		struct in6_addr source;
		struct in6_addr destination;
		uint32_t length;
		uint8_t zero[3];
		uint8_t next_header;
	}__attribute__((packed))pseudo;
	uint32_t sum;
	pseudo=(struct ipv6_pseudo_header){
		.source=*source,
		.destination=*destination,
		.length=htonl((uint32_t)length),
		.next_header=protocol,
	};
	sum=inet_checksum_partial(&pseudo,sizeof(pseudo),0);
	return inet_checksum_finish(inet_checksum_partial(data,length,sum));
}

uint32_t ipv6_read_be32(const void*source){
	uint32_t value;
	memcpy(&value,source,sizeof(value));
	return ntohl(value);
}

int ipv6_packet_create_ex(
	uint8_t protocol,const struct in6_addr*source,
	const struct in6_addr*destination,const void*payload,size_t length,
	uint8_t hop_limit,uint8_t traffic_class,uint8_t**out,size_t*total
){
	struct ipv6hdr*header;
	uint8_t*packet;
	size_t bytes;
	if(unlikely(!source||!destination||(!payload&&length)||!out||!total))
		RET(EINVAL);
	if(unlikely(length>UINT16_MAX))RET(EMSGSIZE);
	bytes=sizeof(*header)+length;
	packet=zalloc(bytes);
	if(unlikely(!packet))RET(ENOMEM);
	header=(struct ipv6hdr*)packet;
	header->version=6;
	header->priority=traffic_class>>4;
	header->flow_lbl[0]=(uint8_t)((traffic_class&0x0f)<<4);
	header->payload_len=htons((uint16_t)length);
	header->nexthdr=protocol;
	header->hop_limit=hop_limit;
	header->saddr=*source;
	header->daddr=*destination;
	if(length)memcpy(packet+sizeof(*header),payload,length);
	*out=packet;
	*total=bytes;
	return 0;
}

int ipv6_packet_create(
	uint8_t protocol,const struct in6_addr*source,
	const struct in6_addr*destination,const void*payload,size_t length,
	uint8_t hop_limit,uint8_t**out,size_t*total
){
	return ipv6_packet_create_ex(
		protocol,source,destination,payload,length,hop_limit,0,out,total
	);
}

void ipv6_multicast_hardware(
	uint8_t hardware[ETH_ALEN],const struct in6_addr*address
){
	hardware[0]=0x33;
	hardware[1]=0x33;
	memcpy(hardware+2,address->s6_addr+12,4);
}

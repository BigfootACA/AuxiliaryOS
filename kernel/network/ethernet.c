/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "ethernet"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<netinet/in.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/netdevice.h>
#include<kernel/ethernet.h>

bool ethernet_address_broadcast(const uint8_t address[6]){
	static const uint8_t broadcast[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xff,
	};
	return address&&!memcmp(address,broadcast,sizeof(broadcast));
}

bool ethernet_address_valid(const uint8_t address[6]){
	static const uint8_t zero[ETH_ALEN]={0};
	return address&&!memcmp(address,zero,sizeof(zero))?false:
		!(address[0]&1)&&!ethernet_address_broadcast(address);
}

int ethernet_xmit(
	net_device*dev,const uint8_t destination[6],uint16_t protocol,
	const void*payload,size_t length
){
	net_device_info info;
	ethernet_header*header;
	uint8_t*frame;
	size_t bytes,padded;
	int r;
	if(unlikely(!dev||!destination||(!payload&&length)))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))RET(EAFNOSUPPORT);
	if(unlikely(length>info.mtu||length>SIZE_MAX-ETH_HLEN))RET(EMSGSIZE);
	bytes=ETH_HLEN+length,padded=MAX(bytes,(size_t)ETH_ZLEN);
	if(unlikely(!(frame=zalloc(padded))))RET(ENOMEM);
	header=(ethernet_header*)frame;
	memcpy(header->destination,destination,ETH_ALEN);
	memcpy(header->source,info.dev_addr,ETH_ALEN);
	header->protocol=htons(protocol);
	if(length)memcpy(frame+ETH_HLEN,payload,length);
	r=netdev_xmit(dev,frame,padded);
	free(frame);
	return r;
}

int ethernet_receive(net_device*dev,const void*frame,size_t length){
	const ethernet_header*header=frame;
	net_device_info info;
	bool accepted;
	if(unlikely(!dev||!frame||length<ETH_HLEN))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))RET(EAFNOSUPPORT);
	accepted=has_bit(info.flags,NETDEV_F_PROMISC)||
		!memcmp(header->destination,info.dev_addr,ETH_ALEN)||
		ethernet_address_broadcast(header->destination)||
		((header->destination[0]&1)&&has_bit(info.flags,NETDEV_F_MULTICAST));
	if(!accepted)RET(EHOSTUNREACH);
	return netdev_receive(
		dev,ntohs(header->protocol),(const uint8_t*)frame+ETH_HLEN,
		length-ETH_HLEN
	);
}

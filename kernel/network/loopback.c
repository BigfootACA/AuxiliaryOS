/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Software loopback netdevice.
 */

#define TAG "loopback"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/ipv4.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>

static int loopback_open(net_device*dev){
	return netdev_set_carrier(dev,true);
}

static int loopback_stop(net_device*dev){
	return netdev_set_carrier(dev,false);
}

static uint8_t loopback_packet_type(uint16_t protocol,const void*packet,size_t length){
	const uint8_t*bytes=packet;
	if(protocol==ETH_P_IP&&length>=20&&
		(bytes[0]>>4)==4&&(bytes[16]&0xf0)==0xe0)
		return PACKET_MULTICAST;
	if(protocol==ETH_P_IPV6&&length>=40&&bytes[24]==0xff)
		return PACKET_MULTICAST;
	return PACKET_LOOPBACK;
}

static int loopback_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	if(mtu>=ETH_MIN_MTU&&mtu<=UINT16_MAX)return 0;
	return SETERR(EINVAL);
}

static int loopback_xmit_protocol(
	net_device*dev,uint16_t protocol,const void*packet,size_t length
){
	net_packet_info info={.packet_type=PACKET_OUTGOING,.outgoing=true};
	/* Loopback delivers the payload without taking the transmit lock again. */
	(void)netdev_packet_outgoing(dev,protocol,packet,length,&info);
	info.packet_type=loopback_packet_type(protocol,packet,length);
	info.outgoing=false;
	return netdev_receive_info(dev,protocol,packet,length,&info);
}

static int loopback_xmit(net_device*dev,const void*packet,size_t length){
	return loopback_xmit_protocol(dev,ETH_P_IP,packet,length);
}

static const net_device_ops loopback_ops={
	.open=loopback_open,
	.stop=loopback_stop,
	.start_xmit=loopback_xmit,
	.start_xmit_protocol=loopback_xmit_protocol,
	.set_mtu=loopback_set_mtu,
};

static void loopback_init(void){
	net_device*dev;
	int r;
	if(unlikely(!(dev=netdev_alloc(0,"lo",&loopback_ops)))){
		log_error("allocate loopback failed: %s",strerror(errno?:ENOMEM));
		return;
	}
	dev->type=ARPHRD_LOOPBACK;
	dev->flags=NETDEV_F_LOOPBACK|NETDEV_F_NOARP;
	dev->mtu=UINT16_MAX;
	if((r=netdev_register(dev))!=0||(r=netdev_set_up(dev,true))!=0){
		log_error("register loopback failed: %s",strerror(r));
		if(dev->registered)netdev_unregister(dev);
		netdev_put(dev);
		return;
	}
	r=ipv4_address_set(
		dev,htonl(INADDR_LOOPBACK),htonl(0xff000000U),htonl(0x7fffffffU)
	);
	if(r)
		log_error("configure loopback address failed: %s",strerror(r));
	/* Keep the registry reference; loopback lives for the kernel lifetime. */
}
KERNEL_CONSTRUCTOR(loopback_init);

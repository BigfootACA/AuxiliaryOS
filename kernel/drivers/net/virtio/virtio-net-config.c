/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VirtIO network configuration-change processing and peer announcements.
 */

#define TAG "virtio-net"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<kernel/task/handoff.h>
#include<netinet/icmp6.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/ipv6.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include "virtio-net-private.h"

typedef struct vnet_arp_packet{
	uint16_t hardware_type;
	uint16_t protocol_type;
	uint8_t hardware_length;
	uint8_t protocol_length;
	uint16_t operation;
	uint8_t sender_hardware[ETH_ALEN];
	uint32_t sender_protocol;
	uint8_t target_hardware[ETH_ALEN];
	uint32_t target_protocol;
}cdecl_attr_packed vnet_arp_packet;

static int vnet_announce_ipv4(net_device*dev,const net_device_info*device){
	static const uint8_t broadcast[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xff,
	};
	ipv4_address_info addresses[IPV4_ADDRESS_MAX];
	size_t written=0;
	int result=0;
	CHKRET(ipv4_address_snapshot(
		addresses,ARRAY_SIZE(addresses),&written,NULL
	));
	for(size_t i=0;i<written;i++){
		vnet_arp_packet packet;
		int r;
		if(addresses[i].ifindex!=device->ifindex)continue;
		memzero(&packet,sizeof(packet));
		packet.hardware_type=htons(ARPHRD_ETHER);
		packet.protocol_type=htons(ETH_P_IP);
		packet.hardware_length=ETH_ALEN;
		packet.protocol_length=sizeof(packet.sender_protocol);
		packet.operation=htons(ARPOP_REQUEST);
		memcpy(packet.sender_hardware,device->dev_addr,ETH_ALEN);
		packet.sender_protocol=addresses[i].address;
		packet.target_protocol=addresses[i].address;
		r=ethernet_xmit(dev,broadcast,ETH_P_ARP,&packet,sizeof(packet));
		if(!result&&r)result=r;
	}
	return result;
}

static uint16_t vnet_ipv6_checksum(
	const struct in6_addr*source,const struct in6_addr*destination,
	const void*data,size_t length
){
	struct vnet_ipv6_pseudo_header{
		struct in6_addr source;
		struct in6_addr destination;
		uint32_t length;
		uint8_t zero[3];
		uint8_t next_header;
	}cdecl_attr_packed pseudo;
	uint32_t sum;
	memzero(&pseudo,sizeof(pseudo));
	pseudo.source=*source;
	pseudo.destination=*destination;
	pseudo.length=htonl((uint32_t)length);
	pseudo.next_header=IPPROTO_ICMPV6;
	sum=inet_checksum_partial(&pseudo,sizeof(pseudo),0);
	return inet_checksum_finish(inet_checksum_partial(data,length,sum));
}

static int vnet_announce_ipv6(const net_device_info*device){
	struct in6_addr all_nodes={
		.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0,0,1},
	};
	ipv6_address_info*addresses;
	size_t capacity,total=0,written=0;
	int result=0,r;
	CHKRET(ipv6_address_snapshot(NULL,0,NULL,&total));
	if(!total)return 0;
	capacity=MIN(total,(size_t)IPV6_ADDRESS_MAX);
	addresses=zalloc(capacity*sizeof(*addresses));
	if(unlikely(!addresses))RET(ENOMEM);
	if((r=ipv6_address_snapshot(addresses,capacity,&written,NULL))!=0){
		free(addresses);
		return r;
	}
	for(size_t i=0;i<written;i++){
		struct{
			struct nd_neighbor_advert advertisement;
			uint8_t option[8];
		}cdecl_attr_packed message;
		if(
			addresses[i].ifindex!=device->ifindex||
			(addresses[i].flags&(IPV6_ADDRESS_F_DADFAILED|IPV6_ADDRESS_F_TENTATIVE))
		)continue;
		memzero(&message,sizeof(message));
		message.advertisement.nd_na_type=ND_NEIGHBOR_ADVERT;
		message.advertisement.nd_na_flags_reserved=htonl(ND_NA_FLAG_OVERRIDE);
		message.advertisement.nd_na_target=addresses[i].address;
		message.option[0]=ND_OPT_TARGET_LINKADDR;
		message.option[1]=1;
		memcpy(message.option+2,device->dev_addr,ETH_ALEN);
		message.advertisement.nd_na_cksum=vnet_ipv6_checksum(
			&addresses[i].address,&all_nodes,&message,sizeof(message)
		);
		r=ipv6_output(
			IPPROTO_ICMPV6,&addresses[i].address,&all_nodes,
			&message,sizeof(message),255,device->ifindex,true
		);
		if(!result&&r)result=r;
	}
	free(addresses);
	return result;
}

static int vnet_announce_peers(net_device*dev){
	net_device_info device;
	int ipv4,ipv6;
	CHKRET(netdev_get_info(dev,&device));
	if(
		device.type!=ARPHRD_ETHER||device.addr_len!=ETH_ALEN||
		(device.flags&NETDEV_F_NOARP)
	)return 0;
	ipv4=vnet_announce_ipv4(dev,&device);
	ipv6=vnet_announce_ipv6(&device);
	return ipv4?:ipv6;
}

static int vnet_read_status(virtio_net*net,uint16_t*status){
	if(unlikely(!net||!status))RET(EINVAL);
	*status=VIRTIO_NET_S_LINK_UP;
	if(!(net->vdev->features&BIT(VIRTIO_NET_F_STATUS)))return 0;
	CHKRET(vnet_read_config(
		net->vdev,VNET_CONFIG_STATUS,status,sizeof(*status)
	));
	*status=vnet_le16(*status);
	return 0;
}

int vnet_link_up(virtio_net*net,bool*up){
	uint16_t status;
	if(unlikely(!up))RET(EINVAL);
	CHKRET(vnet_read_status(net,&status));
	*up=(status&VIRTIO_NET_S_LINK_UP)!=0;
	return 0;
}

int vnet_update_link_settings(virtio_net*net){
	uint32_t speed=NETDEV_SPEED_UNKNOWN,configured_speed;
	uint8_t duplex=NETDEV_DUPLEX_UNKNOWN,configured_duplex;
	int r;
	if(unlikely(!net||!net->netdev))RET(ENODEV);
	if(net->vdev->features&BIT(VIRTIO_NET_F_SPEED_DUPLEX)){
		r=vnet_read_config(
			net->vdev,VNET_CONFIG_SPEED,
			&configured_speed,sizeof(configured_speed)
		);
		if(!r){
			configured_speed=vnet_le32(configured_speed);
			if(configured_speed<=INT_MAX)speed=configured_speed;
		}
		r=vnet_read_config(
			net->vdev,VNET_CONFIG_DUPLEX,
			&configured_duplex,sizeof(configured_duplex)
		);
		if(!r&&(configured_duplex==NETDEV_DUPLEX_HALF||
			configured_duplex==NETDEV_DUPLEX_FULL))duplex=configured_duplex;
	}
	return netdev_set_link_settings(net->netdev,speed,duplex);
}

static void vnet_process_config(virtio_net*net){
	net_device*dev;
	uint16_t status;
	uintn_t flags;
	bool active,carrier;
	int r;
	if((r=vnet_read_status(net,&status))!=0){
		log_warn("virtio-net: read device status failed: %s",strerror(r));
		return;
	}
	carrier=(status&VIRTIO_NET_S_LINK_UP)!=0;
	flags=spinlock_lock_irqsave(&net->lock);
	dev=net->netdev;
	active=dev&&net->admin_up&&!net->stopping;
	spinlock_unlock_irqrestore(&net->lock,flags);
	if((status&VIRTIO_NET_S_ANNOUNCE)&&(net->vdev->features&BIT(VIRTIO_NET_F_GUEST_ANNOUNCE))){
		if(active&&(r=vnet_announce_peers(dev))!=0)
			log_warn("%s: peer announcement failed: %s",dev->name,strerror(r));
		if((r=vnet_ack_link_announce(net))!=0)
			log_warn("%s: link announcement ACK failed: %s",dev?dev->name:"virtio-net",strerror(r));
	}
	flags=spinlock_lock_irqsave(&net->lock);
	active=active&&net->netdev==dev&&net->admin_up&&!net->stopping;
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(active&&carrier&&(r=vnet_update_link_settings(net))!=0)
		log_warn("%s: update link settings failed: %s",dev->name,strerror(r));
	flags=spinlock_lock_irqsave(&net->lock);
	active=active&&net->netdev==dev&&net->admin_up&&!net->stopping;
	if(active){
		net->carrier_up=carrier;
		if(carrier)(void)netdev_tx_wake(dev);
		else (void)netdev_tx_stop(dev);
		(void)netdev_set_carrier(dev,carrier);
	}
	spinlock_unlock_irqrestore(&net->lock,flags);
}

void vnet_config_changed(virtio_device*vdev){
	virtio_net*net=vdev?vdev->driver_data:NULL;
	uintn_t flags;
	if(!net)return;
	flags=spinlock_lock_irqsave(&net->lock);
	if(!net->stopping){
		net->config_pending=true;
		wait_queue_wake_one(&net->config_wait);
	}
	spinlock_unlock_irqrestore(&net->lock,flags);
}

int vnet_config_worker(void*arg){
	virtio_net*net=arg;
	uintn_t flags;
	int r;
	if(unlikely(!net))RET(EINVAL);
	for(;;){
		flags=spinlock_lock_irqsave(&net->lock);
		while(!net->config_pending&&!net->stopping){
			r=sched_handoff_wait(
				&net->config_wait,&net->lock,&flags,0
			);
			if(r){
				spinlock_unlock_irqrestore(&net->lock,flags);
				return r;
			}
		}
		if(net->stopping){
			spinlock_unlock_irqrestore(&net->lock,flags);
			return 0;
		}
		net->config_pending=false;
		spinlock_unlock_irqrestore(&net->lock,flags);
		vnet_process_config(net);
	}
}

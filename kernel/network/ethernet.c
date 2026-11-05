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
#include<linux/if_packet.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/gro.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/time/timer.h>
#include<kernel/core/boot-info.h>
#include<kernel/pci/pci.h>

bool ethernet_address_broadcast(const uint8_t address[6]){
	static const uint8_t broadcast[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xff,
	};
	return address&&!memcmp(address,broadcast,sizeof(broadcast));
}

bool ethernet_address_valid(const uint8_t address[6]){
	static const uint8_t zero[ETH_ALEN]={0};
	if(!address||!memcmp(address,zero,sizeof(zero)))return false;
	return !(address[0]&1)&&!ethernet_address_broadcast(address);
}

int ethernet_boot_address(const pci_dev*pci,uint8_t address[6]){
	const struct boot_pci_mac*found=NULL;
	if(!pci||!pci->bus||!pci->bus->domain||!address)return EINVAL;
	if(boot_info.pci_mac_count>BOOT_PCI_MAC_MAX)return EINVAL;
	for(unsigned int i=0;i<boot_info.pci_mac_count;i++){
		const struct boot_pci_mac*entry=&boot_info.pci_macs[i];
		if(entry->segment!=pci->bus->domain->number||
			entry->bus!=pci->bus->number||entry->devfn!=pci->devfn)continue;
		if(!ethernet_address_valid(entry->address))return EINVAL;
		if(found&&memcmp(found->address,entry->address,ETH_ALEN))return EEXIST;
		found=entry;
	}
	if(!found)return ENOENT;
	memcpy(address,found->address,ETH_ALEN);
	return 0;
}

void ethernet_random_address(uint8_t address[6]){
	static unsigned sequence;
	if(hwrng_read_random(address,ETH_ALEN,true)){
		uint64_t value=(timer_read_tick()+
			__atomic_add_fetch(&sequence,1,__ATOMIC_RELAXED)*0x9e3779b97f4a7c15ULL)*
			0xbf58476d1ce4e5b9ULL;
		memcpy(address,&value,ETH_ALEN);
	}
	address[0]=(uint8_t)((address[0]&0xfe)|0x02);
}

typedef struct ethernet_vlan_header{
	uint16_t tci;
	uint16_t protocol;
}__attribute__((packed))ethernet_vlan_header;

static bool ethernet_vlan_protocol(uint16_t protocol){
	return protocol==ETH_P_8021Q||protocol==ETH_P_8021AD||protocol==ETH_P_QINQ1;
}

int ethernet_xmit_from(
	net_device*dev,const uint8_t destination[6],uint16_t protocol,
	const void*payload,size_t length,void*origin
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
	bytes=ETH_HLEN+length;
	padded=MAX(bytes,(size_t)ETH_ZLEN);
	if(unlikely(!(frame=zalloc(padded))))RET(ENOMEM);
	header=(ethernet_header*)frame;
	memcpy(header->destination,destination,ETH_ALEN);
	memcpy(header->source,info.dev_addr,ETH_ALEN);
	header->protocol=htons(protocol);
	if(length)memcpy(frame+ETH_HLEN,payload,length);
	r = netdev_queue_xmit(dev, frame, padded);
	if(!r){
		net_packet_info packet_info={
			.link_header=frame,
			.link_header_length=ETH_HLEN,
			.source_address=header->source,
			.source_address_length=ETH_ALEN,
			.packet_type=PACKET_OUTGOING,
			.outgoing=true,
			.origin=origin,
		};
		(void)netdev_packet_outgoing(
			dev,protocol,frame+ETH_HLEN,length,&packet_info
		);
	}
	free(frame);
	return r;
}

int ethernet_xmit(
	net_device*dev,const uint8_t destination[6],uint16_t protocol,
	const void*payload,size_t length
){
	return ethernet_xmit_from(dev,destination,protocol,payload,length,NULL);
}

static int ethernet_receive_common(
	net_device*dev,const void*frame,size_t length,
	const net_packet_info*metadata,net_gro*gro
){
	const ethernet_header*header=frame;
	const uint8_t*payload=(const uint8_t*)frame+ETH_HLEN;
	net_packet_info packet_info=metadata?*metadata:(net_packet_info){0};
	net_device_info info;
	uint16_t protocol;
	size_t header_length=ETH_HLEN;
	bool accepted;
	if(unlikely(!dev||!frame||length<ETH_HLEN))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))RET(EAFNOSUPPORT);
	if(unlikely(!ethernet_address_valid(header->source)))RET(EPROTO);
	// a port's every frame is its bridge's, which passes it on or takes it
	{
		int r;
		if(ethernet_port_receive(dev,frame,length,metadata,&r))return r?SETERR(r):0;
	}
	/*
	 * Tagged for a vlan made on this interface: that one's, untagged.
	 * Tagged for none, it is this one's as it was, its tags passed over.
	 */
	if(ntohs(header->protocol)==ETH_P_8021Q&&length>=ETH_HLEN+sizeof(ethernet_vlan_header)){
		const ethernet_vlan_header*tag=(const ethernet_vlan_header*)((const uint8_t*)frame+ETH_HLEN);
		net_device*upper=ethernet_vlan_device(dev,ntohs(tag->tci)&0x0fff);
		if(upper){
			uint8_t*inner=malloc(length-sizeof(*tag));
			int r=ENOMEM;
			if(inner){
				memcpy(inner,frame,2*ETH_ALEN);
				memcpy(inner+2*ETH_ALEN,(const uint8_t*)frame+ETH_HLEN+2,length-ETH_HLEN-2);
				r=ethernet_receive_info(upper,inner,length-sizeof(*tag),metadata);
				free(inner);
			}
			netdev_put(upper);
			return r;
		}
	}
	accepted=has_bit(info.flags,NETDEV_F_PROMISC)||
		!memcmp(header->destination,info.dev_addr,ETH_ALEN)||
		ethernet_address_broadcast(header->destination)||
		((header->destination[0]&1)&&(
			has_bit(info.flags,NETDEV_F_ALLMULTI)
	));
	if(!accepted){
		uintn_t flags=spinlock_lock_irqsave(&dev->lock);
		dev->stats.rx_dropped++;
		spinlock_unlock_irqrestore(&dev->lock,flags);
		RET(EHOSTUNREACH);
	}
	protocol=ntohs(header->protocol);
	while(ethernet_vlan_protocol(protocol)){
		const ethernet_vlan_header*vlan;
		if(unlikely(length-header_length<sizeof(*vlan)))RET(EPROTO);
		vlan=(const ethernet_vlan_header*)((const uint8_t*)frame+header_length);
		header_length+=sizeof(*vlan);
		protocol=ntohs(vlan->protocol);
	}
	if(unlikely(length-header_length>info.mtu))RET(EMSGSIZE);
	packet_info.link_header=frame;
	packet_info.link_header_length=header_length;
	packet_info.source_address=header->source;
	packet_info.source_address_length=ETH_ALEN;
	packet_info.packet_type=ethernet_address_broadcast(header->destination)?
		PACKET_BROADCAST:(header->destination[0]&1)?
		PACKET_MULTICAST:memcmp(
			header->destination,info.dev_addr,ETH_ALEN
		)?PACKET_OTHERHOST:PACKET_HOST;
	packet_info.outgoing=false;
	packet_info.origin=NULL;
	payload=(const uint8_t*)frame+header_length;
	if(gro)
		return net_gro_receive(
			gro,dev,protocol,payload,length-header_length,&packet_info
		);
	return netdev_receive_info(dev,protocol,payload,length-header_length,&packet_info);
}

int ethernet_receive_info(
	net_device*dev,const void*frame,size_t length,const net_packet_info*info
){
	return ethernet_receive_common(dev,frame,length,info,NULL);
}

int ethernet_gro_receive(net_gro*gro,net_device*dev,const void*frame,size_t length){
	return ethernet_receive_common(dev,frame,length,NULL,gro);
}

int ethernet_receive(net_device*dev,const void*frame,size_t length){
	return ethernet_receive_info(dev,frame,length,NULL);
}

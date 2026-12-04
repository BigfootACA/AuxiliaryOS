/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 neighbour discovery protocol handling and retry worker.
 */

#define TAG "ipv6-ndp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<linux/if_ether.h>
#include<linux/ipv6.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include "ipv6-private.h"

static void ipv6_maintenance(work_struct*work);
DECLARE_DELAYED_WORK(ipv6_maintenance_work,ipv6_maintenance);
static spinlock maintenance_lock=spinlock_initiator;
static uint64_t maintenance_deadline=IPV6_INFINITE_DEADLINE;

void ipv6_maintenance_schedule(uint64_t deadline){
	uintn_t flags=spinlock_lock_irqsave(&maintenance_lock);
	if(deadline<maintenance_deadline){
		uint64_t now=ipv6_now_ms();
		maintenance_deadline=deadline;
		mod_delayed_work(system_wq,&ipv6_maintenance_work,deadline>now?deadline-now:0);
	}
	spinlock_unlock_irqrestore(&maintenance_lock,flags);
}

static void ipv6_maintenance(work_struct*work){
	// a work item runs once at a time, so these need not be on the stack
	static struct ipv6_retry_request{
		net_device*dev;
		struct in6_addr source;
		struct in6_addr address;
	}requests[IPV6_NDP_RESOLUTION_MAX];
	ipv6_resolution*resolution,*completed=NULL,*expired=NULL;
	uint64_t now,next;
	size_t count;
	(void)work;
	uintn_t flags=spinlock_lock_irqsave(&maintenance_lock);
	if(!delayed_work_pending(&ipv6_maintenance_work))
		maintenance_deadline=IPV6_INFINITE_DEADLINE;
	spinlock_unlock_irqrestore(&maintenance_lock,flags);
	{
		ipv6_config_maintenance();
		now=ipv6_now_ms();
		next=ipv6_fragment_expire(now);
		count=0;
		spinlock_lock(&ipv6_neighbor_lock);
		for(ipv6_resolution**at=&ipv6_resolutions;*at;){
			ipv6_neighbor_entry*known;
			resolution=*at;
			known=ipv6_neighbor_find_locked(resolution->dev,&resolution->address);
			if(known&&(known->flags&IPV6_NEIGHBOR_F_COMPLETE)){
				*at=resolution->next;
				resolution->next=completed;
				completed=resolution;
				ipv6_resolution_count--;
				ipv6_pending_count-=resolution->count;
				continue;
			}
			if(resolution->next_retry_ms>now){
				next=MIN(next,resolution->next_retry_ms);
				at=&resolution->next;
				continue;
			}
			if(resolution->retries>=IPV6_NDP_RETRIES){
				*at=resolution->next;
				resolution->next=expired;
				expired=resolution;
				ipv6_resolution_count--;
				ipv6_pending_count-=resolution->count;
				continue;
			}
			resolution->retries++;
			resolution->next_retry_ms=now+IPV6_NDP_RETRANS_MS;
			next=MIN(next,resolution->next_retry_ms);
			if(count<ARRAY_SIZE(requests)){
				requests[count].dev=netdev_get(resolution->dev);
				requests[count].source=resolution->source;
				requests[count].address=resolution->address;
				if(requests[count].dev)count++;
			}
			at=&resolution->next;
		}
		spinlock_unlock(&ipv6_neighbor_lock);
		while(completed){
			uint8_t hardware[ETH_ALEN];
			resolution=completed;
			completed=completed->next;
			if(ipv6_neighbor_lookup_internal(resolution->dev,&resolution->address,hardware,NULL)==0)
				ipv6_resolution_xmit(resolution,hardware);
			ipv6_resolution_free(resolution);
		}
		while(expired){
			resolution=expired;
			expired=expired->next;
			ipv6_resolution_free(resolution);
		}
		for(size_t i=0;i<count;i++){
			(void)ipv6_ndp_send_request(requests[i].dev,&requests[i].source,&requests[i].address);
			netdev_put(requests[i].dev);
		}
	}
	ipv6_maintenance_schedule(MIN(next,ipv6_config_next_deadline()));
}

static int ipv6_ndp_option_hardware(const uint8_t*options,size_t length,uint8_t type,const uint8_t**hardware){
	const uint8_t*found=NULL;
	if(hardware)*hardware=NULL;
	while(length){
		size_t option_length;
		if(length<sizeof(struct nd_opt_hdr))return EPROTO;
		if(!options[1])return EPROTO;
		option_length=(size_t)options[1]*8U;
		if(option_length>length)return EPROTO;
		if(options[0]==type){
			if(option_length!=8U||found)return EPROTO;
			found=options+2;
		}
		options+=option_length;
		length-=option_length;
	}
	if(hardware)*hardware=found;
	return 0;
}

static int ipv6_ndp_send_advertisement(
	net_device*dev,const struct in6_addr*target,
	const struct in6_addr*destination,const uint8_t destination_hardware[ETH_ALEN],
	bool solicited
){
	struct{
		struct nd_neighbor_advert advertisement;
		uint8_t option[8];
	}__attribute__((packed))message;
	struct in6_addr all_nodes={
		.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0,0,1},
	};
	const struct in6_addr*peer=destination;
	net_device_info info;
	uint8_t hardware[ETH_ALEN],*packet=NULL;
	size_t total;
	int r;
	if(unlikely(!dev||!target||!destination||!ipv6_address_on_device(dev,target)))RET(EADDRNOTAVAIL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))RET(EAFNOSUPPORT);
	if(ipv6_address_unspecified(destination)){
		peer=&all_nodes;
		solicited=false;
	}
	memzero(&message,sizeof(message));
	message.advertisement.nd_na_type=ND_NEIGHBOR_ADVERT;
	message.advertisement.nd_na_flags_reserved=htonl(ND_NA_FLAG_OVERRIDE|(solicited?ND_NA_FLAG_SOLICITED:0));
	message.advertisement.nd_na_target=*target;
	message.option[0]=ND_OPT_TARGET_LINKADDR;
	message.option[1]=1;
	memcpy(message.option+2,info.dev_addr,ETH_ALEN);
	message.advertisement.nd_na_cksum=ipv6_checksum(target,peer,IPPROTO_ICMPV6,&message,sizeof(message));
	CHKRET(ipv6_packet_create(IPPROTO_ICMPV6,target,peer,&message,sizeof(message),255,&packet,&total));
	if(ipv6_address_multicast(peer))ipv6_multicast_hardware(hardware,peer);
	else if(destination_hardware&&ethernet_address_valid(destination_hardware))
		memcpy(hardware,destination_hardware,ETH_ALEN);
	else{
		free(packet);
		RET(EHOSTUNREACH);
	}
	r=ethernet_xmit(dev,hardware,ETH_P_IPV6,packet,total);
	free(packet);
	if(r)return SETERR(r);
	return 0;
}

int ipv6_ndp_input(
	net_device*dev,const struct ipv6hdr*ip,const void*payload,size_t length,
	const net_packet_info*packet_info
){
	const struct icmp6_hdr*icmp=payload;
	const struct in6_addr*target;
	const uint8_t*hardware=NULL,*wire_hardware=NULL;
	uint32_t advertisement_flags=0;
	bool learned=false;
	int r;
	if(unlikely(!dev||!ip||!payload))RET(EINVAL);
	if(unlikely(length<sizeof(*icmp)))RET(EPROTO);
	if(icmp->icmp6_type!=ND_NEIGHBOR_SOLICIT&&icmp->icmp6_type!=ND_NEIGHBOR_ADVERT)return ENOPROTOOPT;
	if(unlikely(ip->hop_limit!=255||icmp->icmp6_code!=0||length<sizeof(struct nd_neighbor_solicit)))RET(EPROTO);
	if(packet_info&&packet_info->source_address_length==ETH_ALEN)wire_hardware=packet_info->source_address;
	if(icmp->icmp6_type==ND_NEIGHBOR_SOLICIT){
		struct nd_neighbor_solicit solicitation;
		struct in6_addr solicited_node;
		memcpy(&solicitation,payload,sizeof(solicitation));
		target=&solicitation.nd_ns_target;
		r=ipv6_ndp_option_hardware(
			(const uint8_t*)payload+sizeof(solicitation),
			length-sizeof(solicitation),ND_OPT_SOURCE_LINKADDR,&hardware
		);
		if(r)return SETERR(r);
		if(unlikely(ipv6_address_multicast(target)||(ipv6_address_unspecified(&ip->saddr)&&hardware)))RET(EPROTO);
		ipv6_solicited_node(&solicited_node,target);
		if(ipv6_address_unspecified(&ip->saddr)&&!ipv6_address_equal(&ip->daddr,&solicited_node))RET(EPROTO);
		if(hardware&&(!ethernet_address_valid(hardware)||(wire_hardware&&memcmp(hardware,wire_hardware,ETH_ALEN))))RET(EPROTO);
		if(ipv6_address_unspecified(&ip->saddr)&&ipv6_dad_mark_duplicate(dev,target))return 0;
		if(ipv6_address_tentative_on_device(dev,target))return 0;
		if(!ipv6_address_on_device(dev,target))return ENOPROTOOPT;
		if(!ipv6_address_unspecified(&ip->saddr)&&hardware&&!ipv6_address_on_device(dev,&ip->saddr))
			learned=ipv6_neighbor_learn(dev,&ip->saddr,hardware);
		if(learned)ipv6_pending_flush(dev,&ip->saddr);
		return ipv6_ndp_send_advertisement(
			dev,target,&ip->saddr,hardware?:wire_hardware,
			!ipv6_address_unspecified(&ip->saddr)
		);
	}
	{
		struct nd_neighbor_advert advertisement;
		memcpy(&advertisement,payload,sizeof(advertisement));
		target=&advertisement.nd_na_target;
		advertisement_flags=ntohl(advertisement.nd_na_flags_reserved);
		r=ipv6_ndp_option_hardware(
			(const uint8_t*)payload+sizeof(advertisement),
			length-sizeof(advertisement),ND_OPT_TARGET_LINKADDR,&hardware
		);
		if(r)return SETERR(r);
		if(
			unlikely(
				ipv6_address_multicast(target)||ipv6_address_unspecified(&ip->saddr)||
				((advertisement_flags&ND_NA_FLAG_SOLICITED)&&ipv6_address_multicast(&ip->daddr))
			)
		)RET(EPROTO);
		if(!hardware)hardware=wire_hardware;
		if(!hardware||!ethernet_address_valid(hardware)||(wire_hardware&&memcmp(hardware,wire_hardware,ETH_ALEN)))RET(EPROTO);
		if(ipv6_dad_mark_duplicate(dev,target))return 0;
		if(!ipv6_address_on_device(dev,target))learned=ipv6_neighbor_learn(dev,target,hardware);
		if(learned)ipv6_pending_flush(dev,target);
	}
	return 0;
}

struct in6_addr ipv6_device_source(net_device*dev,const struct in6_addr*target){
	ipv6_address_entry*entry;
	struct in6_addr result=IN6ADDR_ANY_INIT;
	spinlock_lock(&ipv6_config_lock);
	entry=ipv6_source_for_target_locked(dev,target);
	if(entry)result=entry->address;
	spinlock_unlock(&ipv6_config_lock);
	return result;
}

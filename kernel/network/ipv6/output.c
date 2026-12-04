/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 neighbour resolution and packet output.
 */

#define TAG "ipv6-output"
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
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<linux/ipv6.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include "ipv6-private.h"

void ipv6_pending_packet_free(ipv6_pending_packet*pending){
	if(!pending)return;
	free(pending->packet);
	free(pending);
}

void ipv6_resolution_free(ipv6_resolution*resolution){
	ipv6_pending_packet*pending;
	if(!resolution)return;
	while(resolution->head){
		pending=resolution->head;
		resolution->head=pending->next;
		ipv6_pending_packet_free(pending);
	}
	netdev_put(resolution->dev);
	free(resolution);
}

static ipv6_resolution*ipv6_resolution_find_locked(
	net_device*dev,const struct in6_addr*address
){
	ipv6_resolution*resolution;
	for(resolution=ipv6_resolutions;resolution;resolution=resolution->next)
		if(
			resolution->dev==dev&&ipv6_address_equal(&resolution->address,address)
		)return resolution;
	return NULL;
}

void ipv6_resolution_xmit(
	ipv6_resolution*resolution,const uint8_t hardware[ETH_ALEN]
){
	ipv6_pending_packet*pending;
	while(resolution&&resolution->head){
		pending=resolution->head;
		resolution->head=pending->next;
		(void)ethernet_xmit(
			resolution->dev,hardware,ETH_P_IPV6,
			pending->packet,pending->length
		);
		ipv6_pending_packet_free(pending);
	}
	if(resolution){
		resolution->tail=NULL;
		resolution->count=0;
	}
}

void ipv6_pending_flush(
	net_device*dev,const struct in6_addr*address
){
	ipv6_resolution**at,*ready=NULL,*resolution;
	ipv6_neighbor_entry*known;
	uint8_t hardware[ETH_ALEN];
	if(!dev||!address)return;
	spinlock_lock(&ipv6_neighbor_lock);
	/* The neighbour lock protects both cache and pending resolution state. */
	known=ipv6_neighbor_find_locked(dev,address);
	if(!known||(known->flags&IPV6_NEIGHBOR_F_COMPLETE)==0){
		spinlock_unlock(&ipv6_neighbor_lock);
		return;
	}
	memcpy(hardware,known->hardware,ETH_ALEN);
	for(at=&ipv6_resolutions;*at;){
		if((*at)->dev!=dev||!ipv6_address_equal(&(*at)->address,address)){
			at=&(*at)->next;
			continue;
		}
		resolution=*at;
		*at=resolution->next;
		resolution->next=ready;
		ready=resolution;
		ipv6_resolution_count--;
		ipv6_pending_count-=resolution->count;
	}
	spinlock_unlock(&ipv6_neighbor_lock);
	while(ready){
		resolution=ready;
		ready=ready->next;
		ipv6_resolution_xmit(resolution,hardware);
		ipv6_resolution_free(resolution);
	}
}

void ipv6_pending_discard_device(net_device*dev){
	ipv6_resolution**at,*removed=NULL,*resolution;
	if(!dev)return;
	spinlock_lock(&ipv6_neighbor_lock);
	for(at=&ipv6_resolutions;*at;){
		if((*at)->dev!=dev){
			at=&(*at)->next;
			continue;
		}
		resolution=*at;
		*at=resolution->next;
		resolution->next=removed;
		removed=resolution;
		ipv6_resolution_count--;
		ipv6_pending_count-=resolution->count;
	}
	spinlock_unlock(&ipv6_neighbor_lock);
	while(removed){
		resolution=removed;
		removed=removed->next;
		ipv6_resolution_free(resolution);
	}
}

static int ipv6_pending_queue(
	net_device*dev,const struct in6_addr*source,
	const struct in6_addr*address,const void*packet,size_t length
){
	ipv6_pending_packet*pending;
	ipv6_resolution*resolution,*allocated;
	ipv6_neighbor_entry*known;
	struct in6_addr resolution_source;
	bool first=false;
	if(unlikely(!dev||!source||!address||!packet||!length))RET(EINVAL);
	if(unlikely(length>UINT16_MAX+IPV6_HEADER_LENGTH))RET(EMSGSIZE);
	pending=zalloc(sizeof(*pending));
	if(unlikely(!pending))RET(ENOMEM);
	pending->packet=malloc(length);
	if(unlikely(!pending->packet)){
		free(pending);
		RET(ENOMEM);
	}
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated)){
		ipv6_pending_packet_free(pending);
		RET(ENOMEM);
	}
	allocated->dev=netdev_get(dev);
	if(unlikely(!allocated->dev)){
		free(allocated);
		ipv6_pending_packet_free(pending);
		RET(ENODEV);
	}
	memcpy(pending->packet,packet,length);
	pending->length=length;
	resolution_source=*source;
	spinlock_lock(&ipv6_config_lock);
	{
		ipv6_address_entry*selected=ipv6_source_for_target_locked(dev,address);
		if(selected)resolution_source=selected->address;
	}
	spinlock_unlock(&ipv6_config_lock);
	allocated->source=resolution_source;
	allocated->address=*address;
	spinlock_lock(&ipv6_neighbor_lock);
	known=ipv6_neighbor_find_locked(dev,address);
	if(known&&(known->flags&IPV6_NEIGHBOR_F_COMPLETE)){
		spinlock_unlock(&ipv6_neighbor_lock);
		ipv6_resolution_free(allocated);
		ipv6_pending_packet_free(pending);
		RET(EALREADY);
	}
	resolution=ipv6_resolution_find_locked(dev,address);
	if(
		(resolution&&resolution->count>=IPV6_NDP_PENDING_PER_NEIGHBOR)||ipv6_pending_count>=IPV6_NDP_PENDING_TOTAL_MAX||
		(!resolution&&ipv6_resolution_count>=IPV6_NDP_RESOLUTION_MAX)
	){
		spinlock_unlock(&ipv6_neighbor_lock);
		ipv6_resolution_free(allocated);
		ipv6_pending_packet_free(pending);
		RET(ENOBUFS);
	}
	if(!resolution){
		resolution=allocated;
		allocated=NULL;
		resolution->retries=1;
		resolution->next_retry_ms=ipv6_now_ms()+IPV6_NDP_RETRANS_MS;
		ipv6_maintenance_schedule(resolution->next_retry_ms);
		resolution->next=ipv6_resolutions;
		ipv6_resolutions=resolution;
		ipv6_resolution_count++;
		first=true;
	}
	if(resolution->tail)resolution->tail->next=pending;
	else resolution->head=pending;
	resolution->tail=pending;
	resolution->count++;
	ipv6_pending_count++;
	spinlock_unlock(&ipv6_neighbor_lock);
	ipv6_resolution_free(allocated);
	if(first)(void)ipv6_ndp_send_request(dev,source,address);
	return 0;
}

static int ipv6_link_output(
	net_device*dev,const struct in6_addr*source,
	const struct in6_addr*destination,const struct in6_addr*next_hop,
	const void*packet,size_t length,bool nonblock,bool multicast_loop
){
	net_device_info info;
	uint8_t hardware[ETH_ALEN];
	int r;
	(void)nonblock;
	CHKRET(netdev_get_info(dev,&info));
	if(info.type==ARPHRD_LOOPBACK){
		if(ipv6_address_multicast(destination)&&!multicast_loop)return 0;
		r=netdev_xmit_protocol(dev,ETH_P_IPV6,packet,length);
		if(r==EHOSTUNREACH&&ipv6_address_multicast(destination))r=0;
		return r;
	}
	if(ipv6_address_is_local(destination)){
		net_packet_info packet_info={
			.packet_type=PACKET_LOOPBACK,
			.outgoing=false,
		};
		net_packet_info outgoing={
			.packet_type=PACKET_OUTGOING,
			.outgoing=true,
		};
		(void)netdev_packet_outgoing(
			dev,ETH_P_IPV6,packet,length,&outgoing
		);
		return netdev_receive_info(
			dev,ETH_P_IPV6,packet,length,&packet_info
		);
	}
	if(info.type!=ARPHRD_ETHER)RET(EAFNOSUPPORT);
	if(ipv6_address_multicast(destination))
		ipv6_multicast_hardware(hardware,destination);
	else{
		r=ipv6_neighbor_lookup_internal(dev,next_hop,hardware,NULL);
		if(r==ENOENT){
			if(info.flags&NETDEV_F_NOARP)RET(EHOSTUNREACH);
			r=ipv6_pending_queue(
				dev,source,next_hop,packet,length
			);
			if(!r)return 0;
			if(r!=EALREADY)return r;
			CHKRET(ipv6_neighbor_lookup_internal(
				dev,next_hop,hardware,NULL
			));
		}else if(r)return SETERR(r);
	}
	return ethernet_xmit(dev,hardware,ETH_P_IPV6,packet,length);
}

static int ipv6_output_parameters(
	uint8_t protocol,const struct in6_addr*source,
	const struct in6_addr*destination,const void*payload,size_t length,
	uint8_t hop_limit,uint32_t bound_ifindex,bool nonblock,bool dont_route,
	bool multicast_loop,uint8_t traffic_class
){
	ipv6_route_result route;
	net_device_info info;
	struct in6_addr selected_source;
	uint8_t*packet=NULL;
	size_t total,mtu;
	int r;
	if(unlikely(!source||!destination||(!payload&&length)||ipv6_address_unspecified(destination)))RET(EDESTADDRREQ);
	if(unlikely(ipv6_address_multicast(source)))RET(EADDRNOTAVAIL);
	CHKRET(ipv6_route_lookup(destination,bound_ifindex,dont_route,&route));
	selected_source=ipv6_address_unspecified(source)?route.source:*source;
	if(!ipv6_source_on_device(route.device,&selected_source)){
		r=EADDRNOTAVAIL;
		goto done;
	}
	if((r=netdev_get_info(route.device,&info))!=0)goto done;
	mtu=route.mtu?MIN((size_t)route.mtu,(size_t)info.mtu):info.mtu;
	if(mtu<IPV6_MIN_MTU||length>mtu-IPV6_HEADER_LENGTH){
		r=EMSGSIZE;
		goto done;
	}
	r=ipv6_packet_create_ex(
		protocol,&selected_source,destination,payload,length,hop_limit,
		traffic_class,&packet,&total
	);
	if(r)goto done;
	r=ipv6_link_output(
		route.device,&selected_source,destination,&route.next_hop,
		packet,total,nonblock,multicast_loop
	);
	if(
		!r&&multicast_loop&&ipv6_address_multicast(destination)&&
		info.type!=ARPHRD_LOOPBACK
	){
		net_packet_info packet_info={
			.packet_type=PACKET_LOOPBACK,
			.outgoing=false,
		};
		(void)netdev_receive_info(
			route.device,ETH_P_IPV6,packet,total,&packet_info
		);
	}
	done:
	free(packet);
	netdev_put(route.device);
	if(r)return SETERR(r);
	return 0;
}

int ipv6_output_ex_loop(
	uint8_t protocol,const struct in6_addr*source,
	const struct in6_addr*destination,const void*payload,size_t length,
	uint8_t hop_limit,uint32_t bound_ifindex,bool nonblock,bool dont_route,
	bool multicast_loop
){
	return ipv6_output_parameters(
		protocol,source,destination,payload,length,hop_limit,bound_ifindex,
		nonblock,dont_route,multicast_loop,0
	);
}

int ipv6_output_flow_loop(
	const inet_flow*flow,uint8_t protocol,const void*payload,size_t length,
	uint8_t hop_limit,bool nonblock,bool dont_route,bool multicast_loop
){
	struct in6_addr source,destination;
	if(unlikely(!flow))RET(EINVAL);
	memcpy(source.s6_addr,flow->local.address.addr.v6,sizeof(source.s6_addr));
	memcpy(destination.s6_addr,flow->remote.address.addr.v6,sizeof(destination.s6_addr));
	return ipv6_output_parameters(
		protocol,&source,&destination,payload,length,hop_limit,flow->local.ifindex,
		nonblock,dont_route,multicast_loop,
		flow->output_options?flow->traffic_class:0
	);
}

int ipv6_output_ex(
	uint8_t protocol,const struct in6_addr*source,
	const struct in6_addr*destination,const void*payload,size_t length,
	uint8_t hop_limit,uint32_t bound_ifindex,bool nonblock,bool dont_route
){
	return ipv6_output_ex_loop(
		protocol,source,destination,payload,length,hop_limit,bound_ifindex,
		nonblock,dont_route,true
	);
}

int ipv6_output(
	uint8_t protocol,const struct in6_addr*source,
	const struct in6_addr*destination,const void*payload,size_t length,
	uint8_t hop_limit,uint32_t bound_ifindex,bool nonblock
){
	return ipv6_output_ex(
		protocol,source,destination,payload,length,hop_limit,bound_ifindex,
		nonblock,false
	);
}

int ipv6_ndp_send_request(
	net_device*dev,const struct in6_addr*source,
	const struct in6_addr*target
){
	struct{
		struct nd_neighbor_solicit solicitation;
		uint8_t option[8];
	}__attribute__((packed))message;
	struct in6_addr destination;
	net_device_info info;
	uint8_t hardware[ETH_ALEN],*packet=NULL;
	size_t message_length,total;
	int r;
	if(unlikely(!dev||!source||!target||ipv6_address_unspecified(target)||ipv6_address_multicast(target)))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))
		RET(EAFNOSUPPORT);
	memzero(&message,sizeof(message));
	message.solicitation.nd_ns_type=ND_NEIGHBOR_SOLICIT;
	message.solicitation.nd_ns_target=*target;
	message_length=sizeof(message.solicitation);
	if(!ipv6_address_unspecified(source)){
		message.option[0]=ND_OPT_SOURCE_LINKADDR;
		message.option[1]=1;
		memcpy(message.option+2,info.dev_addr,ETH_ALEN);
		message_length=sizeof(message);
	}
	ipv6_solicited_node(&destination,target);
	message.solicitation.nd_ns_cksum=ipv6_checksum(
		source,&destination,IPPROTO_ICMPV6,&message,message_length
	);
	CHKRET(ipv6_packet_create(
		IPPROTO_ICMPV6,source,&destination,&message,message_length,255,
		&packet,&total
	));
	ipv6_multicast_hardware(hardware,&destination);
	r=ethernet_xmit(dev,hardware,ETH_P_IPV6,packet,total);
	free(packet);
	if(r)return SETERR(r);
	return 0;
}

int ipv6_ndp_send_router_solicitation(
	net_device*dev,const struct in6_addr*source
){
	struct{
		struct nd_router_solicit solicitation;
		uint8_t option[8];
	}__attribute__((packed))message;
	static const struct in6_addr all_routers={
		.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0,0,2},
	};
	net_device_info info;
	uint8_t hardware[ETH_ALEN],*packet=NULL;
	size_t total;
	int r;
	if(unlikely(!dev||!source||ipv6_address_unspecified(source)))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))
		RET(EAFNOSUPPORT);
	memzero(&message,sizeof(message));
	message.solicitation.nd_rs_type=ND_ROUTER_SOLICIT;
	message.option[0]=ND_OPT_SOURCE_LINKADDR;
	message.option[1]=1;
	memcpy(message.option+2,info.dev_addr,ETH_ALEN);
	message.solicitation.nd_rs_cksum=ipv6_checksum(
		source,&all_routers,IPPROTO_ICMPV6,&message,sizeof(message)
	);
	CHKRET(ipv6_packet_create(
		IPPROTO_ICMPV6,source,&all_routers,&message,sizeof(message),255,
		&packet,&total
	));
	ipv6_multicast_hardware(hardware,&all_routers);
	r=ethernet_xmit(dev,hardware,ETH_P_IPV6,packet,total);
	free(packet);
	if(r)return SETERR(r);
	return 0;
}

bool ipv6_dad_mark_duplicate(
	net_device*dev,const struct in6_addr*target
){
	ipv6_address_entry*entry;
	bool duplicate=false;
	spinlock_lock(&ipv6_config_lock);
	entry=ipv6_address_find_locked(dev,target);
	if(entry&&(entry->flags&IPV6_ADDRESS_F_TENTATIVE)){
		entry->flags&=~IPV6_ADDRESS_F_TENTATIVE;
		entry->flags|=IPV6_ADDRESS_F_DADFAILED;
		duplicate=true;
	}
	spinlock_unlock(&ipv6_config_lock);
	return duplicate;
}

bool ipv6_address_tentative_on_device(
	net_device*dev,const struct in6_addr*target
){
	ipv6_address_entry*entry;
	bool tentative;
	spinlock_lock(&ipv6_config_lock);
	entry=ipv6_address_find_locked(dev,target);
	tentative=entry&&(entry->flags&IPV6_ADDRESS_F_TENTATIVE);
	spinlock_unlock(&ipv6_config_lock);
	return tentative;
}

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 packet parsing and protocol dispatch.
 */

#define TAG "ipv6-input"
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
#include<netinet/icmp6.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<linux/ipv6.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/udp.h>
#include "ipv6-private.h"

static int ipv6_input_internal(
	net_device*dev,const void*packet,size_t length,
	const net_packet_info*packet_info,size_t fragment_boundary
){
	struct ipv6hdr header;
	const uint8_t*payload;
	size_t payload_length,offset,extension_length,next_header_offset;
	uint8_t protocol,next;
	unsigned extensions=0;
	unsigned extension_stage=0;
	bool seen_hop=false,seen_routing=false,seen_fragment=false;
	bool seen_pre_destination=false,seen_final_destination=false;
	bool destination_local;
	bool boundary_seen=fragment_boundary==SIZE_MAX;
	inet_packet_info info;
	int r;
	if(unlikely(!dev||!packet||length<sizeof(header)))RET(EINVAL);
	memcpy(&header,packet,sizeof(header));
	if(unlikely(header.version!=6))RET(EPROTO);
	payload_length=ntohs(header.payload_len);
	if(unlikely(payload_length>length-sizeof(header)))RET(EPROTO);
	if(unlikely(ipv6_address_multicast(&header.saddr)))RET(EPROTO);
	if(
		unlikely(
			(ipv6_address_loopback(&header.saddr)||ipv6_address_loopback(&header.daddr))&&
			!(__atomic_load_n(&dev->flags,__ATOMIC_ACQUIRE)&NETDEV_F_LOOPBACK)
		)
	)RET(EPROTO);
	(void)ipv6_link_local_ensure(dev);
	destination_local=ipv6_destination_input_local(dev,&header.daddr);
	if(!destination_local&&!ipv6_address_multicast(&header.daddr))
		RET(EHOSTUNREACH);
	payload=(const uint8_t*)packet+sizeof(header);
	offset=0;
	protocol=header.nexthdr;
	next_header_offset=offsetof(struct ipv6hdr,nexthdr);
	for(;;){
		if(unlikely(offset>payload_length))RET(EPROTO);
		if(!boundary_seen){
			if(unlikely(offset>fragment_boundary))RET(EPROTO);
			if(offset==fragment_boundary){
				if(unlikely(seen_fragment||extension_stage>3||++extensions>8))RET(EPROTO);
				seen_fragment=true;
				extension_stage=4;
				boundary_seen=true;
			}
		}
		if(
			protocol!=IPPROTO_HOPOPTS&&protocol!=IPPROTO_ROUTING&&
			protocol!=IPPROTO_DSTOPTS&&protocol!=IPPROTO_FRAGMENT
		)break;
		if(unlikely(++extensions>8))RET(EPROTO);
		if(protocol==IPPROTO_FRAGMENT){
			ipv6_fragment_header fragment;
			uint16_t offset_flags;
			size_t fragment_offset,data_length;
			bool more;
			uint8_t*reassembled=NULL;
			size_t reassembled_length=0,reassembled_boundary=0;
			if(
				unlikely(
					seen_fragment||extension_stage==2||extension_stage>3||
					payload_length-offset<sizeof(fragment)
				)
			)RET(EPROTO);
			memcpy(&fragment,payload+offset,sizeof(fragment));
			offset_flags=ntohs(fragment.offset_flags);
			if(unlikely(fragment.reserved||(offset_flags&0x0006U)))RET(EPROTO);
			fragment_offset=offset_flags&0xfff8U;
			more=has_bit(offset_flags,0x0001U);
			data_length=payload_length-offset-sizeof(fragment);
			seen_fragment=true;
			extension_stage=4;
			if(!fragment_offset&&!more){
				next_header_offset=sizeof(header)+offset;
				offset+=sizeof(fragment);
				protocol=fragment.next_header;
				continue;
			}
			r=ipv6_fragment_reassemble(
				dev,packet,&header,offset,next_header_offset,&fragment,
				payload+offset+sizeof(fragment),data_length,
				fragment_offset,more,&reassembled,&reassembled_length,
				&reassembled_boundary
			);
			if(r==EINPROGRESS)return 0;
			if(r)return r;
			r=ipv6_input_internal(dev,reassembled,reassembled_length,packet_info,reassembled_boundary);
			free(reassembled);
			return r;
		}
		switch(protocol){
			case IPPROTO_HOPOPTS:
				if(unlikely(seen_hop||offset||extension_stage!=0))RET(EPROTO);
				seen_hop=true;
				extension_stage=1;
				break;
			case IPPROTO_ROUTING:
				if(unlikely(seen_routing||extension_stage>2))RET(EPROTO);
				seen_routing=true;
				extension_stage=3;
				break;
			case IPPROTO_DSTOPTS:
				if(extension_stage<=1){
					if(unlikely(seen_pre_destination))RET(EPROTO);
					seen_pre_destination=true;
					extension_stage=2;
				}else{
					if(unlikely(extension_stage==2||seen_final_destination))RET(EPROTO);
					seen_final_destination=true;
					extension_stage=5;
				}
				break;
		}
		if((r=ipv6_extension_header(protocol,payload+offset,payload_length-offset,&extension_length,&next))!=0)return r;
		next_header_offset=sizeof(header)+offset;
		offset+=extension_length;
		protocol=next;
	}
	if(unlikely(!boundary_seen))RET(EPROTO);
	if(protocol==IPPROTO_AH||protocol==IPPROTO_ESP)RET(EOPNOTSUPP);
	/*
	 * A packet addressed to a group this host has not joined is not ours,
	 * whether or not it carries an upper-layer payload. Answering the
	 * no-payload case first used to accept those silently.
	 */
	if(!destination_local){
		inet_address group;
		inet_address_set_ipv6(&group,header.daddr.s6_addr);
		if(protocol!=IPPROTO_UDP||!udp_multicast_joined(dev,&group))
			RET(EHOSTUNREACH);
	}
	if(protocol==IPPROTO_NONE)return 0;
	payload+=offset;
	payload_length-=offset;
	memzero(&info,sizeof(info));
	info.dev=dev;
	info.ifindex=dev->ifindex;
	info.hop_limit=header.hop_limit;
	info.multicast=ipv6_address_multicast(&header.daddr);
	if(packet_info&&packet_info->rx_segments>1&&!offset&&!seen_fragment){
		info.checksum_validated=packet_info->offload.checksum_state==NETDEV_CHECKSUM_VALIDATED;
		info.gro_size=packet_info->offload.gso_size;
	}
	inet_address_set_ipv6(&info.source,header.saddr.s6_addr);
	inet_address_set_ipv6(&info.destination,header.daddr.s6_addr);
	if(info.multicast){
		struct in6_addr local=ipv6_device_source(dev,&header.saddr);
		inet_address_set_ipv6(&info.local_address,local.s6_addr);
	}else info.local_address=info.destination;
	if(protocol==IPPROTO_ICMPV6){
		struct icmp6_hdr icmp;
		if(
			unlikely(
				payload_length<sizeof(icmp)||
				ipv6_checksum(&header.saddr,&header.daddr,IPPROTO_ICMPV6,payload,payload_length)!=0
			)
		)RET(EBADMSG);
		memcpy(&icmp,payload,sizeof(icmp));
		ipv6_raw_deliver(dev,&header,protocol,payload,payload_length);
		if(icmp.icmp6_type==ND_NEIGHBOR_SOLICIT||icmp.icmp6_type==ND_NEIGHBOR_ADVERT){
			r=ipv6_ndp_input(dev,&header,payload,payload_length,packet_info);
			return r==ENOPROTOOPT?0:r;
		}
		if(icmp.icmp6_type==ND_ROUTER_ADVERT)
			return ipv6_ra_input(dev,&header,payload,payload_length,packet_info);
		if(
			icmp.icmp6_type==ICMP6_DST_UNREACH||
			icmp.icmp6_type==ICMP6_PACKET_TOO_BIG||
			icmp.icmp6_type==ICMP6_TIME_EXCEEDED||
			icmp.icmp6_type==ICMP6_PARAM_PROB
		)
			return ipv6_icmp_transport_error(dev,&header,payload,payload_length);
		if(
			icmp.icmp6_type==MLD_LISTENER_QUERY||icmp.icmp6_type==MLD_LISTENER_REPORT||
			icmp.icmp6_type==MLD_LISTENER_REDUCTION||icmp.icmp6_type==MLD2_LISTENER_REPORT
		){
			if(
				header.hop_limit!=1||icmp.icmp6_code!=0||
				(!ipv6_address_unspecified(&header.saddr)&&!ipv6_address_linklocal(&header.saddr))
			)RET(EPROTO);
			return 0;
		}
		if(
			icmp.icmp6_type==ICMP6_ECHO_REQUEST&&icmp.icmp6_code==0&&
			!info.multicast&&!ipv6_address_unspecified(&header.saddr)
		){
			uint8_t*reply;
			inet_flow flow;
			reply=malloc(payload_length);
			if(!reply)return 0;
			memcpy(reply,payload,payload_length);
			((struct icmp6_hdr*)reply)->icmp6_type=ICMP6_ECHO_REPLY;
			memzero(&flow,sizeof(flow));
			inet_address_set_ipv6(&flow.local.address,header.daddr.s6_addr);
			inet_address_set_ipv6(&flow.remote.address,header.saddr.s6_addr);
			flow.local.ifindex=dev->ifindex;
			(void)ipv6_icmp_output_flow(&flow,reply,payload_length,64,true,false);
			free(reply);
		}
		return 0;
	}
	ipv6_raw_deliver(dev,&header,protocol,payload,payload_length);
	r=inet_transport_receive(protocol,&info,payload,payload_length);
	return r==ENOPROTOOPT?0:r;
}

static int ipv6_input(net_device*dev,const void*packet,size_t length,const net_packet_info*packet_info){
	return ipv6_input_internal(dev,packet,length,packet_info,SIZE_MAX);
}

static int ipv6_packet_receive(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*packet_info,void*private
){
	(void)protocol;
	(void)private;
	if(packet_info&&(packet_info->outgoing||packet_info->packet_type==PACKET_OTHERHOST))return ENOPROTOOPT;
	return ipv6_input(dev,packet,length,packet_info);
}

net_packet_handler ipv6_packet_handler={
	.protocol=ETH_P_IPV6,
	.receive=ipv6_packet_receive,
};

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<netinet/ip.h>
#include<netinet/tcp.h>
#include<linux/ipv6.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/net/gro.h>
#include<kernel/net/inet.h>
#include<kernel/net/masquerade.h>
#include<kernel/net/ipv4.h>

#define GRO_MAX_LENGTH UINT16_MAX
#define GRO_LINK_LENGTH 64U

typedef struct gro_packet{
	inet_flow flow;
	size_t length,network_header,tcp_header,payload;
	uint32_t sequence;
	uint16_t id,fragment;
	uint8_t flags;
	bool flow_valid;
}gro_packet;

typedef struct net_gro_entry{
	net_device*dev;
	net_packet_info info;
	gro_packet first;
	uint16_t protocol,segments;
	size_t length,wire_length;
	uint8_t link[GRO_LINK_LENGTH];
	uint8_t packet[GRO_MAX_LENGTH];
}net_gro_entry;

static bool gro_parse(uint16_t protocol,const void*packet,size_t length,gro_packet*out){
	const uint8_t*wire=packet,*tcp;
	uint16_t checksum;

	memzero(out,sizeof(*out));
	if(protocol==ETH_P_IP){
		struct iphdr ip;

		if(length<sizeof(ip))
			return false;
		memcpy(&ip,packet,sizeof(ip));
		if(ip.version!=4||ip.ihl!=5||ip.protocol!=IPPROTO_TCP)
			return false;
		out->length=ntohs(ip.tot_len);
		out->network_header=sizeof(ip);
		out->id=ntohs(ip.id);
		out->fragment=ntohs(ip.frag_off);
		if(out->fragment&~IP_DF)
			return false;
		if(internet_checksum(packet,sizeof(ip)))
			return false;
		inet_address_set_ipv4(&out->flow.local.address,ip.saddr);
		inet_address_set_ipv4(&out->flow.remote.address,ip.daddr);
	}else if(protocol==ETH_P_IPV6){
		struct ipv6hdr ip;

		if(length<sizeof(ip))
			return false;
		memcpy(&ip,packet,sizeof(ip));
		if(ip.version!=6||ip.nexthdr!=IPPROTO_TCP)
			return false;
		out->length=sizeof(ip)+ntohs(ip.payload_len);
		out->network_header=sizeof(ip);
		inet_address_set_ipv6(&out->flow.local.address,ip.saddr.s6_addr);
		inet_address_set_ipv6(&out->flow.remote.address,ip.daddr.s6_addr);
	}else
		return false;
	if(out->length>length||out->length>GRO_MAX_LENGTH||
		out->length<out->network_header+sizeof(struct tcphdr))
		return false;
	tcp=wire+out->network_header;
	out->tcp_header=(tcp[12]>>4U)*4U;
	if(out->tcp_header<sizeof(struct tcphdr)||
		out->tcp_header>out->length-out->network_header)
		return false;
	memcpy(&out->sequence,tcp+4,4);
	out->sequence=ntohl(out->sequence);
	out->flags=tcp[13];
	memcpy(&out->flow.local.port,tcp,2);
	memcpy(&out->flow.remote.port,tcp+2,2);
	if(!out->flow.local.port||!out->flow.remote.port)
		return false;
	out->flow_valid=true;
	if((out->flags&~TH_PUSH)!=TH_ACK)
		return false;
	if(tcp[12]&0x0fU||tcp[18]||tcp[19])
		return false;
	out->payload=out->length-out->network_header-out->tcp_header;
	if(!out->payload)
		return false;
	return !inet_flow_checksum(&out->flow,IPPROTO_TCP,tcp,
		out->length-out->network_header,&checksum)&&!checksum;
}

static void gro_deliver(net_gro_entry*entry){
	uint8_t*wire=entry->packet;
	uint8_t*tcp=wire+entry->first.network_header;
	uint16_t value;

	if(entry->segments>1){
		if(entry->protocol==ETH_P_IP){
			value=htons((uint16_t)entry->length);
			memcpy(wire+2,&value,2);
			memset(wire+10,0,2);
			value=internet_checksum(wire,entry->first.network_header);
			memcpy(wire+10,&value,2);
		}else{
			value=htons((uint16_t)(entry->length-entry->first.network_header));
			memcpy(wire+4,&value,2);
		}
		memset(tcp+16,0,2);
		(void)inet_flow_checksum(&entry->first.flow,IPPROTO_TCP,tcp,
			entry->length-entry->first.network_header,&value);
		memcpy(tcp+16,&value,2);
		entry->info.offload=(net_packet_offload){
			.checksum_state=NETDEV_CHECKSUM_VALIDATED,
			.gso_type=entry->protocol==ETH_P_IP?NETDEV_GSO_TCPV4:NETDEV_GSO_TCPV6,
			.gso_size=(uint16_t)entry->first.payload,
		};
	}
	entry->info.rx_segments=entry->segments;
	entry->info.rx_wire_length=entry->wire_length;
	(void)netdev_receive_info(entry->dev,entry->protocol,wire,entry->length,&entry->info);
	netdev_put(entry->dev);
	free(entry);
}

void net_gro_flush(net_gro*gro){
	if(!gro)
		return;
	for(unsigned int i=0;i<NET_GRO_FLOWS;i++){
		net_gro_entry*entry=gro->flows[i];

		gro->flows[i]=NULL;
		if(entry)
			gro_deliver(entry);
	}
}

static bool gro_same_flow(const net_gro_entry*entry,net_device*dev,
	uint16_t protocol,const gro_packet*packet
){
	const inet_flow*a=&entry->first.flow,*b=&packet->flow;

	return entry->dev==dev&&entry->protocol==protocol&&
		a->local.port==b->local.port&&a->remote.port==b->remote.port&&
		inet_address_equal(&a->local.address,&b->local.address)&&
		inet_address_equal(&a->remote.address,&b->remote.address);
}

static bool gro_compatible(const net_gro_entry*entry,const gro_packet*packet,
	const uint8_t*wire,const net_packet_info*info
){
	const gro_packet*first=&entry->first;
	const uint8_t*a=entry->packet+first->network_header;
	const uint8_t*b=wire+packet->network_header;
	size_t header=first->network_header+first->tcp_header;

	if(first->tcp_header!=packet->tcp_header||first->network_header!=packet->network_header||
		entry->segments==NET_GRO_SEGMENTS||packet->payload>first->payload||
		packet->payload>GRO_MAX_LENGTH-entry->length||
		packet->sequence!=first->sequence+(uint32_t)(entry->length-header)||
		info->link_header_length!=entry->info.link_header_length||
		memcmp(entry->link,info->link_header,info->link_header_length))
		return false;
	if(entry->protocol==ETH_P_IP){
		if(entry->packet[1]!=wire[1]||entry->packet[8]!=wire[8]||
			first->fragment!=packet->fragment)
			return false;
		if(!(first->fragment&IP_DF)&&packet->id!=(uint16_t)(first->id+entry->segments))
			return false;
	}else if(memcmp(entry->packet,wire,4)||entry->packet[7]!=wire[7])
		return false;
	return !memcmp(a+8,b+8,5)&&!memcmp(a+14,b+14,2)&&
		!memcmp(a+20,b+20,first->tcp_header-20);
}

int net_gro_receive(net_gro*gro,net_device*dev,uint16_t protocol,
	const void*packet,size_t length,const net_packet_info*info
){
	gro_packet parsed={0};
	net_gro_entry*entry;
	unsigned int slot=NET_GRO_FLOWS;

	if(!gro||!dev||!packet)
		RET(EINVAL);
	if(protocol==ETH_P_IP&&ipv4_masquerade_link_active(dev)){
		/* Forward individual packets without a software receive aggregate. */
		net_gro_flush(gro);
		return netdev_receive_info(dev,protocol,packet,length,info);
	}
	if(!info||info->packet_type!=PACKET_HOST||info->outgoing||
		!info->link_header||info->link_header_length<ETH_HLEN||
		info->link_header_length>GRO_LINK_LENGTH||
		info->source_address_length!=ETH_ALEN||
		!gro_parse(protocol,packet,length,&parsed)){
		if(!parsed.flow_valid)
			net_gro_flush(gro);
		else{
			for(unsigned int i=0;i<NET_GRO_FLOWS;i++){
				entry=gro->flows[i];
				if(entry&&gro_same_flow(entry,dev,protocol,&parsed)){
					gro->flows[i]=NULL;
					gro_deliver(entry);
				}
			}
		}
		return netdev_receive_info(dev,protocol,packet,length,info);
	}
	for(unsigned int i=0;i<NET_GRO_FLOWS;i++){
		entry=gro->flows[i];
		if(!entry){
			if(slot==NET_GRO_FLOWS)
				slot=i;
			continue;
		}
		if(!gro_same_flow(entry,dev,protocol,&parsed))
			continue;
		if(gro_compatible(entry,&parsed,packet,info)){
			memcpy(entry->packet+entry->length,
				(const uint8_t*)packet+parsed.network_header+parsed.tcp_header,parsed.payload);
			entry->length+=parsed.payload;
			entry->wire_length+=length;
			entry->segments++;
			if(parsed.flags&TH_PUSH)
				entry->packet[parsed.network_header+13]|=TH_PUSH;
			if((parsed.flags&TH_PUSH)||parsed.payload<entry->first.payload){
				gro->flows[i]=NULL;
				gro_deliver(entry);
			}
			return 0;
		}
		gro->flows[i]=NULL;
		gro_deliver(entry);
		slot=i;
		break;
	}
	if(parsed.flags&TH_PUSH)
		return netdev_receive_info(dev,protocol,packet,length,info);
	if(slot==NET_GRO_FLOWS){
		net_gro_flush(gro);
		slot=0;
	}
	entry=malloc(sizeof(*entry));
	if(!entry)
		return netdev_receive_info(dev,protocol,packet,length,info);
	entry->dev=netdev_get(dev);
	if(!entry->dev){
		free(entry);
		RET(ENODEV);
	}
	entry->info=*info;
	entry->first=parsed;
	entry->protocol=protocol;
	entry->segments=1;
	entry->length=parsed.length;
	entry->wire_length=length;
	memcpy(entry->link,info->link_header,info->link_header_length);
	entry->info.link_header=entry->link;
	entry->info.source_address=entry->link+ETH_ALEN;
	memcpy(entry->packet,packet,parsed.length);
	gro->flows[slot]=entry;
	return 0;
}

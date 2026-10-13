/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Bounded Ethernet transport software segmentation.
 */

#define TAG "netdev-offload"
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
#include<netinet/ip.h>
#include<netinet/tcp.h>
#include<netinet/udp.h>
#include<linux/if_ether.h>
#include<linux/ipv6.h>
#include<kernel/net/inet.h>
#include<kernel/net/netdevice.h>

#define NETDEV_GSO_MAX_VLAN_DEPTH 8U
#define NETDEV_GSO_MAX_IPV6_EXTENSIONS 8U

typedef struct netdev_gso_layout{
	size_t network_offset;
	size_t transport_offset;
	size_t header_length;
	size_t payload_length;
	uint16_t ipv4_id;
	bool ipv6;
}netdev_gso_layout;

typedef struct netdev_vlan_header{
	uint16_t tci;
	uint16_t protocol;
}__attribute__((packed))netdev_vlan_header;

static bool netdev_gso_vlan_protocol(uint16_t protocol){
	return protocol==ETH_P_8021Q||protocol==ETH_P_8021AD||
		protocol==ETH_P_QINQ1||protocol==ETH_P_QINQ2||
		protocol==ETH_P_QINQ3;
}

static int netdev_gso_parse_ethernet(
	const uint8_t*packet,size_t length,size_t*network_offset,
	uint16_t*protocol
){
	struct ethhdr ethernet;
	netdev_vlan_header vlan;
	size_t offset=sizeof(ethernet);
	unsigned depth=0;
	if(unlikely(length<sizeof(ethernet)))RET(EPROTO);
	memcpy(&ethernet,packet,sizeof(ethernet));
	*protocol=ntohs(ethernet.h_proto);
	while(netdev_gso_vlan_protocol(*protocol)){
		if(unlikely(++depth>NETDEV_GSO_MAX_VLAN_DEPTH))RET(E2BIG);
		if(unlikely(offset>length||length-offset<sizeof(vlan)))RET(EPROTO);
		memcpy(&vlan,packet+offset,sizeof(vlan));
		offset+=sizeof(vlan);
		*protocol=ntohs(vlan.protocol);
	}
	*network_offset=offset;
	return 0;
}

static int netdev_gso_parse_ipv4(
	const uint8_t*packet,size_t length,const net_packet_offload*offload,
	uint8_t transport_protocol,netdev_gso_layout*layout
){
	struct iphdr ip;
	size_t ip_length,transport_offset;
	uint16_t fragment;
	if(unlikely(length-layout->network_offset<sizeof(ip)))RET(EPROTO);
	memcpy(&ip,packet+layout->network_offset,sizeof(ip));
	ip_length=(size_t)ip.ihl*4U;
	if(
		unlikely(
			ip.version!=4||ip_length<sizeof(ip)||
			ip_length>length-layout->network_offset
		)
	)RET(EPROTO);
	if(unlikely(ntohs(ip.tot_len)!=length-layout->network_offset))RET(EPROTO);
	fragment=ntohs(ip.frag_off);
	if(unlikely(fragment&(IP_MF|IP_OFFMASK)))RET(EOPNOTSUPP);
	if(unlikely(ip.protocol!=transport_protocol))RET(EPROTONOSUPPORT);
	transport_offset=layout->network_offset+ip_length;
	if(unlikely(offload->checksum_start!=transport_offset))RET(EINVAL);
	layout->transport_offset=transport_offset;
	layout->ipv4_id=ntohs(ip.id);
	layout->ipv6=false;
	return 0;
}

static int netdev_gso_ipv6_option_length(
	const uint8_t*packet,size_t length,size_t offset,uint8_t protocol,
	size_t*extension_length,uint8_t*next
){
	struct ipv6_opt_hdr option;
	if(unlikely(offset>length||length-offset<sizeof(option)))RET(EPROTO);
	memcpy(&option,packet+offset,sizeof(option));
	if(
		protocol!=IPPROTO_HOPOPTS&&protocol!=IPPROTO_DSTOPTS
	)RET(EOPNOTSUPP);
	*extension_length=((size_t)option.hdrlen+1U)*8U;
	if(unlikely(*extension_length<sizeof(option)||*extension_length>length-offset))
		RET(EPROTO);
	*next=option.nexthdr;
	return 0;
}

static int netdev_gso_parse_ipv6(
	const uint8_t*packet,size_t length,const net_packet_offload*offload,
	uint8_t transport_protocol,netdev_gso_layout*layout
){
	struct ipv6hdr ip;
	size_t offset,extension_length=0;
	uint8_t protocol,next=0;
	unsigned extensions=0;
	if(unlikely(length-layout->network_offset<sizeof(ip)))RET(EPROTO);
	memcpy(&ip,packet+layout->network_offset,sizeof(ip));
	if(unlikely(ip.version!=6))RET(EPROTO);
	if(unlikely(ntohs(ip.payload_len)!=length-layout->network_offset-sizeof(ip)))
		RET(EPROTO);
	offset=layout->network_offset+sizeof(ip);
	protocol=ip.nexthdr;
	while(protocol!=transport_protocol){
		if(unlikely(++extensions>NETDEV_GSO_MAX_IPV6_EXTENSIONS))RET(E2BIG);
		if(
			protocol==IPPROTO_FRAGMENT||protocol==IPPROTO_ROUTING||
			protocol==IPPROTO_AH||protocol==IPPROTO_ESP||
			protocol==IPPROTO_MH
		)RET(EOPNOTSUPP);
		CHKRET(netdev_gso_ipv6_option_length(
			packet,length,offset,protocol,&extension_length,&next
		));
		offset+=extension_length;
		protocol=next;
	}
	if(unlikely(offload->checksum_start!=offset))RET(EINVAL);
	layout->transport_offset=offset;
	layout->ipv6=true;
	return 0;
}

static int netdev_gso_parse_tcp(
	const uint8_t*packet,size_t length,const net_packet_offload*offload,
	netdev_gso_layout*layout,size_t*segments
){
	struct tcphdr tcp;
	size_t tcp_length,payload_length;
	if(unlikely(layout->transport_offset>length||length-layout->transport_offset<sizeof(tcp)))
		RET(EPROTO);
	memcpy(&tcp,packet+layout->transport_offset,sizeof(tcp));
	tcp_length=(size_t)tcp.doff*4U;
	if(
		unlikely(
			tcp_length<sizeof(tcp)||tcp_length>length-layout->transport_offset||
			offload->header_length!=layout->transport_offset+tcp_length||
			offload->checksum_offset!=offsetof(struct tcphdr,check)
		)
	)RET(EINVAL);
	if(unlikely(tcp.th_flags&(TH_SYN|TH_RST|TH_URG)))RET(EOPNOTSUPP);
	payload_length=length-offload->header_length;
	if(unlikely(payload_length<=offload->gso_size))RET(EINVAL);
	*segments=payload_length/offload->gso_size+
		(payload_length%offload->gso_size!=0);
	if(unlikely(*segments>NETDEV_GSO_SOFTWARE_MAX_SEGMENTS))RET(E2BIG);
	layout->header_length=offload->header_length;
	layout->payload_length=payload_length;
	return 0;
}

static int netdev_gso_parse(
	const uint8_t*packet,size_t length,const net_packet_offload*offload,
	netdev_gso_layout*layout,size_t*segments
){
	uint16_t protocol;
	if(
		unlikely(
			!packet||!offload||!layout||!segments||
			offload->checksum_state!=NETDEV_CHECKSUM_PARTIAL||
			!offload->gso_size||offload->header_length>=length
		)
	)RET(EINVAL);
	memzero(layout,sizeof(*layout));
	CHKRET(netdev_gso_parse_ethernet(
		packet,length,&layout->network_offset,&protocol
	));
	if(protocol==ETH_P_IP&&offload->gso_type==NETDEV_GSO_TCPV4)
		CHKRET(netdev_gso_parse_ipv4(packet,length,offload,IPPROTO_TCP,layout));
	else if(protocol==ETH_P_IPV6&&offload->gso_type==NETDEV_GSO_TCPV6)
		CHKRET(netdev_gso_parse_ipv6(packet,length,offload,IPPROTO_TCP,layout));
	else RET(EPROTONOSUPPORT);
	return netdev_gso_parse_tcp(packet,length,offload,layout,segments);
}

static int netdev_gso_parse_udp(
	const uint8_t*packet,size_t length,const net_packet_offload*offload,
	netdev_gso_layout*layout,size_t*segments
){
	struct udphdr udp;
	size_t payload_length;
	uint16_t protocol;
	if(
		unlikely(
			!packet||!offload||!layout||!segments||
			offload->checksum_state!=NETDEV_CHECKSUM_PARTIAL||
			!offload->gso_size||offload->header_length>=length||offload->ecn
		)
	)RET(EINVAL);
	memzero(layout,sizeof(*layout));
	CHKRET(netdev_gso_parse_ethernet(
		packet,length,&layout->network_offset,&protocol
	));
	if(protocol==ETH_P_IP&&offload->gso_type==NETDEV_GSO_UDPV4)
		CHKRET(netdev_gso_parse_ipv4(packet,length,offload,IPPROTO_UDP,layout));
	else if(protocol==ETH_P_IPV6&&offload->gso_type==NETDEV_GSO_UDPV6)
		CHKRET(netdev_gso_parse_ipv6(packet,length,offload,IPPROTO_UDP,layout));
	else RET(EPROTONOSUPPORT);
	if(
		unlikely(
			layout->transport_offset>length||
			length-layout->transport_offset<sizeof(udp)||
			offload->header_length!=layout->transport_offset+sizeof(udp)||
			offload->checksum_offset!=offsetof(struct udphdr,check)
		)
	)RET(EINVAL);
	memcpy(&udp,packet+layout->transport_offset,sizeof(udp));
	if(unlikely(ntohs(udp.len)!=length-layout->transport_offset))RET(EPROTO);
	payload_length=length-offload->header_length;
	if(unlikely(payload_length<=offload->gso_size))RET(EINVAL);
	*segments=payload_length/offload->gso_size+
		(payload_length%offload->gso_size!=0);
	if(unlikely(*segments>NETDEV_GSO_SOFTWARE_MAX_SEGMENTS))RET(E2BIG);
	layout->header_length=offload->header_length;
	layout->payload_length=payload_length;
	return 0;
}

static uint16_t netdev_gso_tcp_checksum_ipv4(
	const uint8_t*segment,size_t segment_length,
	const netdev_gso_layout*layout
){
	struct ipv4_pseudo_header{
		uint32_t source;
		uint32_t destination;
		uint8_t zero;
		uint8_t protocol;
		uint16_t length;
	}__attribute__((packed))pseudo;
	struct iphdr ip;
	size_t tcp_length=segment_length-layout->transport_offset;
	uint32_t sum;
	memcpy(&ip,segment+layout->network_offset,sizeof(ip));
	pseudo=(struct ipv4_pseudo_header){
		.source=ip.saddr,
		.destination=ip.daddr,
		.protocol=IPPROTO_TCP,
		.length=htons((uint16_t)tcp_length),
	};
	sum=inet_checksum_partial(&pseudo,sizeof(pseudo),0);
	return inet_checksum_finish(
		inet_checksum_partial(segment+layout->transport_offset,tcp_length,sum)
	);
}

static uint16_t netdev_gso_tcp_checksum_ipv6(
	const uint8_t*segment,size_t segment_length,
	const netdev_gso_layout*layout
){
	struct ipv6_pseudo_header{
		struct in6_addr source;
		struct in6_addr destination;
		uint32_t length;
		uint8_t zero[3];
		uint8_t next_header;
	}__attribute__((packed))pseudo;
	struct ipv6hdr ip;
	size_t tcp_length=segment_length-layout->transport_offset;
	uint32_t sum;
	memcpy(&ip,segment+layout->network_offset,sizeof(ip));
	pseudo=(struct ipv6_pseudo_header){
		.source=ip.saddr,
		.destination=ip.daddr,
		.length=htonl((uint32_t)tcp_length),
		.next_header=IPPROTO_TCP,
	};
	sum=inet_checksum_partial(&pseudo,sizeof(pseudo),0);
	return inet_checksum_finish(
		inet_checksum_partial(segment+layout->transport_offset,tcp_length,sum)
	);
}

static uint16_t netdev_gso_udp_checksum_ipv4(
	const uint8_t*segment,size_t segment_length,
	const netdev_gso_layout*layout
){
	struct ipv4_pseudo_header{
		uint32_t source;
		uint32_t destination;
		uint8_t zero;
		uint8_t protocol;
		uint16_t length;
	}__attribute__((packed))pseudo;
	struct iphdr ip;
	size_t udp_length=segment_length-layout->transport_offset;
	uint32_t sum;
	memcpy(&ip,segment+layout->network_offset,sizeof(ip));
	pseudo=(struct ipv4_pseudo_header){
		.source=ip.saddr,
		.destination=ip.daddr,
		.protocol=IPPROTO_UDP,
		.length=htons((uint16_t)udp_length),
	};
	sum=inet_checksum_partial(&pseudo,sizeof(pseudo),0);
	return inet_checksum_finish(
		inet_checksum_partial(segment+layout->transport_offset,udp_length,sum)
	);
}

static uint16_t netdev_gso_udp_checksum_ipv6(
	const uint8_t*segment,size_t segment_length,
	const netdev_gso_layout*layout
){
	struct ipv6_pseudo_header{
		struct in6_addr source;
		struct in6_addr destination;
		uint32_t length;
		uint8_t zero[3];
		uint8_t next_header;
	}__attribute__((packed))pseudo;
	struct ipv6hdr ip;
	size_t udp_length=segment_length-layout->transport_offset;
	uint32_t sum;
	memcpy(&ip,segment+layout->network_offset,sizeof(ip));
	pseudo=(struct ipv6_pseudo_header){
		.source=ip.saddr,
		.destination=ip.daddr,
		.length=htonl((uint32_t)udp_length),
		.next_header=IPPROTO_UDP,
	};
	sum=inet_checksum_partial(&pseudo,sizeof(pseudo),0);
	return inet_checksum_finish(
		inet_checksum_partial(segment+layout->transport_offset,udp_length,sum)
	);
}

static void netdev_gso_update_network_header(
	uint8_t*segment,size_t segment_length,const netdev_gso_layout*layout,
	size_t index
){
	if(layout->ipv6){
		struct ipv6hdr ip;
		memcpy(&ip,segment+layout->network_offset,sizeof(ip));
		ip.payload_len=htons((uint16_t)(segment_length-layout->network_offset-sizeof(ip)));
		memcpy(segment+layout->network_offset,&ip,sizeof(ip));
	}else{
		struct iphdr ip;
		uint16_t checksum;
		memcpy(&ip,segment+layout->network_offset,sizeof(ip));
		ip.tot_len=htons((uint16_t)(segment_length-layout->network_offset));
		ip.id=htons((uint16_t)(layout->ipv4_id+index));
		ip.check=0;
		memcpy(segment+layout->network_offset,&ip,sizeof(ip));
		checksum=inet_checksum_finish(
			inet_checksum_partial(
				segment+layout->network_offset,(size_t)ip.ihl*4U,0
			)
		);
		memcpy(segment+layout->network_offset+offsetof(struct iphdr,check),&checksum,sizeof(checksum));
	}
}

static void netdev_gso_update_tcp_header(
	uint8_t*segment,size_t segment_length,const netdev_gso_layout*layout,
	size_t payload_offset,bool final
){
	struct tcphdr tcp;
	uint16_t checksum;
	memcpy(&tcp,segment+layout->transport_offset,sizeof(tcp));
	tcp.seq=htonl(ntohl(tcp.seq)+(uint32_t)payload_offset);
	if(!final)tcp.th_flags&=(uint8_t)~(TH_FIN|TH_PUSH);
	if(payload_offset)tcp.th_flags&=(uint8_t)~TH_CWR;
	tcp.check=0;
	memcpy(segment+layout->transport_offset,&tcp,sizeof(tcp));
	if(layout->ipv6)
		checksum=netdev_gso_tcp_checksum_ipv6(segment,segment_length,layout);
	else checksum=netdev_gso_tcp_checksum_ipv4(segment,segment_length,layout);
	memcpy(segment+layout->transport_offset+offsetof(struct tcphdr,check),&checksum,sizeof(checksum));
}

static void netdev_gso_update_udp_header(
	uint8_t*segment,size_t segment_length,const netdev_gso_layout*layout
){
	struct udphdr udp;
	uint16_t checksum;
	memcpy(&udp,segment+layout->transport_offset,sizeof(udp));
	udp.len=htons((uint16_t)(segment_length-layout->transport_offset));
	udp.check=0;
	memcpy(segment+layout->transport_offset,&udp,sizeof(udp));
	if(layout->ipv6)
		checksum=netdev_gso_udp_checksum_ipv6(segment,segment_length,layout);
	else checksum=netdev_gso_udp_checksum_ipv4(segment,segment_length,layout);
	if(!checksum)checksum=UINT16_MAX;
	memcpy(segment+layout->transport_offset+offsetof(struct udphdr,check),&checksum,sizeof(checksum));
}

int netdev_gso_segment_tcp(
	const void*packet,size_t length,const net_packet_offload*offload,
	netdev_segment_emit_fn emit,void*private
){
	const uint8_t*source=packet;
	netdev_gso_layout layout;
	uint8_t*segment;
	size_t segments=0,payload_offset=0,capacity,index;
	int r;
	if(unlikely(!emit))RET(EINVAL);
	CHKRET(netdev_gso_parse(source,length,offload,&layout,&segments));
	if(unlikely(layout.header_length>SIZE_MAX-offload->gso_size))RET(EOVERFLOW);
	capacity=layout.header_length+offload->gso_size;
	if(unlikely(!(segment=malloc(capacity))))RET(ENOMEM);
	for(index=0;index<segments;index++){
		size_t payload=MIN(
			(size_t)offload->gso_size,layout.payload_length-payload_offset
		);
		size_t segment_length=layout.header_length+payload;
		memcpy(segment,source,layout.header_length);
		memcpy(
			segment+layout.header_length,
			source+layout.header_length+payload_offset,payload
		);
		netdev_gso_update_network_header(segment,segment_length,&layout,index);
		netdev_gso_update_tcp_header(
			segment,segment_length,&layout,payload_offset,index+1U==segments
		);
		if((r=emit(segment,segment_length,private))!=0){
			free(segment);
			return SETERR(r);
		}
		payload_offset+=payload;
	}
	free(segment);
	return 0;
}

int netdev_gso_segment_udp(
	const void*packet,size_t length,const net_packet_offload*offload,
	netdev_segment_emit_fn emit,void*private
){
	const uint8_t*source=packet;
	netdev_gso_layout layout;
	uint8_t*segment;
	size_t segments=0,payload_offset=0,capacity,index;
	int r;
	if(unlikely(!emit))RET(EINVAL);
	CHKRET(netdev_gso_parse_udp(source,length,offload,&layout,&segments));
	if(unlikely(layout.header_length>SIZE_MAX-offload->gso_size))RET(EOVERFLOW);
	capacity=layout.header_length+offload->gso_size;
	if(unlikely(!(segment=malloc(capacity))))RET(ENOMEM);
	for(index=0;index<segments;index++){
		size_t payload=MIN(
			(size_t)offload->gso_size,layout.payload_length-payload_offset
		);
		size_t segment_length=layout.header_length+payload;
		memcpy(segment,source,layout.header_length);
		memcpy(
			segment+layout.header_length,
			source+layout.header_length+payload_offset,payload
		);
		netdev_gso_update_network_header(segment,segment_length,&layout,index);
		netdev_gso_update_udp_header(segment,segment_length,&layout);
		if((r=emit(segment,segment_length,private))!=0){
			free(segment);
			return SETERR(r);
		}
		payload_offset+=payload;
	}
	free(segment);
	return 0;
}

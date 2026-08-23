/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VirtIO network partial-checksum translation.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<kernel/virtio/virtio.h>
#include "virtio-net-private.h"

#define VNET_IPV4_MIN_HEADER 20U
#define VNET_IPV6_HEADER 40U
#define VNET_TCP_MIN_HEADER 20U
#define VNET_UDP_HEADER 8U
#define VNET_TCP_CHECKSUM_OFFSET 16U
#define VNET_UDP_CHECKSUM_OFFSET 6U

typedef struct vnet_checksum_layout{
	size_t start;
	size_t length;
	uint32_t pseudo_sum;
	uint16_t offset;
	uint8_t protocol;
	bool ipv6;
}vnet_checksum_layout;

static uint16_t vnet_checksum_read_be16(const uint8_t*data){
	return (uint16_t)((uint16_t)data[0]<<8|data[1]);
}

static void vnet_checksum_write_be16(uint8_t*data,uint16_t value){
	data[0]=(uint8_t)(value>>8);
	data[1]=(uint8_t)value;
}

static uint32_t vnet_checksum_partial(
	const uint8_t*data,size_t length,uint32_t sum
){
	while(length>=2){
		sum+=vnet_checksum_read_be16(data);
		data+=2;
		length-=2;
	}
	if(length)sum+=(uint16_t)data[0]<<8;
	return sum;
}

static uint16_t vnet_checksum_fold(uint32_t sum){
	while(sum>>16)sum=(sum&0xffffU)+(sum>>16);
	return (uint16_t)sum;
}

static uint16_t vnet_checksum_finish(uint32_t sum){
	uint16_t result=(uint16_t)~vnet_checksum_fold(sum);
	return result?:UINT16_MAX;
}

static bool vnet_checksum_vlan(uint16_t protocol){
	return protocol==ETH_P_8021Q||protocol==ETH_P_8021AD||
		protocol==ETH_P_QINQ1||protocol==ETH_P_QINQ2||protocol==ETH_P_QINQ3;
}

static bool vnet_checksum_transport(
	uint8_t*packet,size_t start,size_t length,uint8_t protocol,
	vnet_checksum_layout*layout
){
	uint16_t checksum,checksum_offset;
	if(protocol==IPPROTO_TCP){
		if(length<VNET_TCP_MIN_HEADER||
			(size_t)(packet[start+12]>>4)*4U<VNET_TCP_MIN_HEADER||
			(size_t)(packet[start+12]>>4)*4U>length)
			return false;
		checksum_offset=VNET_TCP_CHECKSUM_OFFSET;
	}else if(protocol==IPPROTO_UDP){
		if(
			length<VNET_UDP_HEADER||vnet_checksum_read_be16(packet+start+4)!=length||
			vnet_checksum_read_be16(packet+start+VNET_UDP_CHECKSUM_OFFSET)==0
		)return false;
		checksum_offset=VNET_UDP_CHECKSUM_OFFSET;
	}else return false;
	if(start>UINT16_MAX||checksum_offset>length-2U)return false;
	checksum=vnet_checksum_read_be16(packet+start+checksum_offset);
	if(!checksum)return false;
	layout->start=start;
	layout->length=length;
	layout->offset=checksum_offset;
	layout->protocol=protocol;
	return true;
}

static bool vnet_checksum_ipv4(
	uint8_t*packet,size_t length,size_t offset,vnet_checksum_layout*layout
){
	uint8_t pseudo[4];
	uint8_t*ip=packet+offset;
	size_t header_length,transport_length;
	uint16_t packet_length,fragments;
	uint8_t protocol;
	uint32_t sum;
	if(length-offset<VNET_IPV4_MIN_HEADER||ip[0]>>4!=4)return false;
	header_length=(size_t)(ip[0]&0x0fU)*4U;
	packet_length=vnet_checksum_read_be16(ip+2);
	if(
		header_length<VNET_IPV4_MIN_HEADER||header_length>packet_length||
		packet_length>length-offset
	)return false;
	fragments=vnet_checksum_read_be16(ip+6);
	if(fragments&0x3fffU)return false;
	protocol=ip[9];
	transport_length=packet_length-header_length;
	if(!vnet_checksum_transport(packet,offset+header_length,transport_length,protocol,layout))return false;
	pseudo[0]=0;
	pseudo[1]=protocol;
	pseudo[2]=(uint8_t)(transport_length>>8);
	pseudo[3]=(uint8_t)transport_length;
	sum=vnet_checksum_partial(ip+12,8,0);
	layout->pseudo_sum=vnet_checksum_partial(pseudo,sizeof(pseudo),sum);
	layout->ipv6=false;
	return true;
}

static bool vnet_checksum_ipv6(
	uint8_t*packet,size_t length,size_t offset,vnet_checksum_layout*layout
){
	uint8_t pseudo[8]={0};
	uint8_t*ip=packet+offset;
	size_t cursor=VNET_IPV6_HEADER,extension_length,packet_length,transport_length;
	uint16_t payload_length;
	uint8_t protocol;
	uint32_t sum;
	if(length-offset<VNET_IPV6_HEADER||ip[0]>>4!=6)return false;
	payload_length=vnet_checksum_read_be16(ip+4);
	packet_length=VNET_IPV6_HEADER+(size_t)payload_length;
	if(!payload_length||packet_length>length-offset)return false;
	protocol=ip[6];
	for(unsigned depth=0;depth<8;depth++){
		if(protocol==IPPROTO_FRAGMENT)return false;
		if(protocol!=IPPROTO_HOPOPTS&&protocol!=IPPROTO_ROUTING&&
			protocol!=IPPROTO_DSTOPTS&&protocol!=IPPROTO_AH)
			break;
		if(packet_length-cursor<2)return false;
		extension_length=protocol==IPPROTO_AH?
			((size_t)ip[cursor+1]+2U)*4U:((size_t)ip[cursor+1]+1U)*8U;
		if(extension_length>packet_length-cursor)return false;
		protocol=ip[cursor];
		cursor+=extension_length;
	}
	transport_length=packet_length-cursor;
	if(!vnet_checksum_transport(packet,offset+cursor,transport_length,protocol,layout))return false;
	pseudo[0]=(uint8_t)(transport_length>>24);
	pseudo[1]=(uint8_t)(transport_length>>16);
	pseudo[2]=(uint8_t)(transport_length>>8);
	pseudo[3]=(uint8_t)transport_length;
	pseudo[7]=protocol;
	sum=vnet_checksum_partial(ip+8,32,0);
	layout->pseudo_sum=vnet_checksum_partial(pseudo,sizeof(pseudo),sum);
	layout->ipv6=true;
	return true;
}

static bool vnet_checksum_parse(
	uint8_t*packet,size_t length,vnet_checksum_layout*layout
){
	size_t offset=ETH_HLEN;
	uint16_t protocol;
	if(!packet||!layout||length<ETH_HLEN)return false;
	protocol=vnet_checksum_read_be16(packet+12);
	while(vnet_checksum_vlan(protocol)){
		if(length-offset<4)return false;
		protocol=vnet_checksum_read_be16(packet+offset+2);
		offset+=4;
	}
	if(protocol==ETH_P_IP)return vnet_checksum_ipv4(packet,length,offset,layout);
	if(protocol==ETH_P_IPV6)return vnet_checksum_ipv6(packet,length,offset,layout);
	return false;
}

static bool vnet_checksum_valid(
	const uint8_t*packet,const vnet_checksum_layout*layout
){
	uint32_t sum=vnet_checksum_partial(
		packet+layout->start,layout->length,layout->pseudo_sum
	);
	return vnet_checksum_fold(sum)==UINT16_MAX;
}

void vnet_prepare_tx_checksum(
	const virtio_net*net,virtio_net_hdr*header,uint8_t*packet,size_t length
){
	vnet_checksum_layout layout;
	uint16_t seed;
	if(
		!net||!header||!packet||
		!(net->vdev->features&BIT(VIRTIO_NET_F_CSUM))||
		!vnet_checksum_parse(packet,length,&layout)||
		!vnet_checksum_valid(packet,&layout)
	)return;
	seed=vnet_checksum_fold(layout.pseudo_sum);
	vnet_checksum_write_be16(packet+layout.start+layout.offset,seed);
	header->flags=VIRTIO_NET_HDR_F_NEEDS_CSUM;
	header->csum_start=vnet_le16((uint16_t)layout.start);
	header->csum_offset=vnet_le16(layout.offset);
}

int vnet_prepare_tx_offload(
	const virtio_net*net,virtio_net_hdr*header,size_t length,
	const net_packet_offload*offload
){
	uint64_t feature;
	uint8_t gso_type=VIRTIO_NET_HDR_GSO_NONE;
	if(
		unlikely(
			!net||!header||!offload||
			offload->checksum_state!=NETDEV_CHECKSUM_PARTIAL||
			offload->checksum_start>length||
			offload->checksum_offset>length-offload->checksum_start||
			length-offload->checksum_start-offload->checksum_offset<2U||
			!(net->vdev->features&BIT(VIRTIO_NET_F_CSUM))
		)
	)RET(EINVAL);
	if(offload->gso_type==NETDEV_GSO_NONE){
		if(offload->header_length||offload->gso_size||offload->ecn)
			RET(EINVAL);
	}else{
		if(offload->gso_type==NETDEV_GSO_TCPV4){
			feature=BIT(VIRTIO_NET_F_HOST_TSO4);
			gso_type=VIRTIO_NET_HDR_GSO_TCPV4;
		}else if(offload->gso_type==NETDEV_GSO_TCPV6){
			feature=BIT(VIRTIO_NET_F_HOST_TSO6);
			gso_type=VIRTIO_NET_HDR_GSO_TCPV6;
		}else if(
			offload->gso_type==NETDEV_GSO_UDPV4||
			offload->gso_type==NETDEV_GSO_UDPV6
		){
			if(
				offload->ecn||offload->checksum_offset!=VNET_UDP_CHECKSUM_OFFSET||
				offload->header_length!=offload->checksum_start+VNET_UDP_HEADER
			)RET(EINVAL);
			feature=BIT(VIRTIO_NET_F_HOST_USO);
			gso_type=VIRTIO_NET_HDR_GSO_UDP_L4;
		}else RET(EINVAL);
		if(
			!offload->gso_size||offload->header_length>=length||
			offload->checksum_start>=offload->header_length||
			offload->checksum_offset>
				offload->header_length-offload->checksum_start||
			offload->header_length-offload->checksum_start-
				offload->checksum_offset<2U||
			length>VNET_GSO_MAX_SIZE||
			!(net->vdev->features&feature)
		)RET(EOPNOTSUPP);
		if(offload->ecn){
			if(!(net->vdev->features&BIT(VIRTIO_NET_F_HOST_ECN)))
				RET(EOPNOTSUPP);
			gso_type|=VIRTIO_NET_HDR_GSO_ECN;
		}
		header->hdr_len=vnet_le16(offload->header_length);
		header->gso_size=vnet_le16(offload->gso_size);
	}
	header->flags=VIRTIO_NET_HDR_F_NEEDS_CSUM;
	header->gso_type=gso_type;
	header->csum_start=vnet_le16(offload->checksum_start);
	header->csum_offset=vnet_le16(offload->checksum_offset);
	return 0;
}

int vnet_prepare_rx_offload(
	const virtio_net*net,const virtio_net_hdr*header,
	uint8_t*packet,size_t length,net_packet_offload*offload
){
	vnet_checksum_layout layout;
	uint64_t feature;
	uint16_t header_length,gso_size,start,offset;
	uint8_t flags,gso_type;
	bool ecn;
	if(unlikely(!net||!header||!packet||!offload))RET(EINVAL);
	memzero(offload,sizeof(*offload));
	flags=header->flags;
	if(
		(flags&~(VIRTIO_NET_HDR_F_NEEDS_CSUM|VIRTIO_NET_HDR_F_DATA_VALID))||
		(flags&(VIRTIO_NET_HDR_F_NEEDS_CSUM|VIRTIO_NET_HDR_F_DATA_VALID))==
			(VIRTIO_NET_HDR_F_NEEDS_CSUM|VIRTIO_NET_HDR_F_DATA_VALID)
	)RET(EPROTO);
	gso_type=header->gso_type;
	ecn=(gso_type&VIRTIO_NET_HDR_GSO_ECN)!=0;
	gso_type&=(uint8_t)~VIRTIO_NET_HDR_GSO_ECN;
	if(gso_type==VIRTIO_NET_HDR_GSO_NONE){
		if(ecn)RET(EPROTO);
		CHKRET(vnet_complete_rx_checksum(net,header,packet,length));
		if(flags&(VIRTIO_NET_HDR_F_NEEDS_CSUM|VIRTIO_NET_HDR_F_DATA_VALID))
			offload->checksum_state=NETDEV_CHECKSUM_VALIDATED;
		return 0;
	}
	if(gso_type==VIRTIO_NET_HDR_GSO_TCPV4){
		feature=BIT(VIRTIO_NET_F_GUEST_TSO4);
		offload->gso_type=NETDEV_GSO_TCPV4;
	}else if(gso_type==VIRTIO_NET_HDR_GSO_TCPV6){
		feature=BIT(VIRTIO_NET_F_GUEST_TSO6);
		offload->gso_type=NETDEV_GSO_TCPV6;
	}else if(gso_type==VIRTIO_NET_HDR_GSO_UDP_L4){
		if(
			ecn||!(flags&VIRTIO_NET_HDR_F_NEEDS_CSUM)||
			!(net->vdev->features&BIT(VIRTIO_NET_F_GUEST_CSUM))||
			!vnet_checksum_parse(packet,length,&layout)||
			layout.protocol!=IPPROTO_UDP
		)RET(EPROTO);
		feature=BIT(
			layout.ipv6?VIRTIO_NET_F_GUEST_USO6:VIRTIO_NET_F_GUEST_USO4
		);
		offload->gso_type=layout.ipv6?NETDEV_GSO_UDPV6:NETDEV_GSO_UDPV4;
	}else RET(EPROTO);
	if(!(net->vdev->features&feature))RET(EPROTO);
	if(ecn&&!(net->vdev->features&BIT(VIRTIO_NET_F_GUEST_ECN)))RET(EPROTO);
	header_length=vnet_le16(header->hdr_len);
	gso_size=vnet_le16(header->gso_size);
	if(!gso_size||header_length>=length||length>VNET_GSO_MAX_SIZE)
		RET(EPROTO);
	if(flags&VIRTIO_NET_HDR_F_NEEDS_CSUM){
		if(!(net->vdev->features&BIT(VIRTIO_NET_F_GUEST_CSUM)))RET(EPROTO);
		start=vnet_le16(header->csum_start);
		offset=vnet_le16(header->csum_offset);
	}else{
		if(!vnet_checksum_parse(packet,length,&layout))RET(EPROTO);
		start=(uint16_t)layout.start;
		offset=layout.offset;
	}
	if(
		start>=header_length||offset>header_length-start||
		header_length-start-offset<2U
	)RET(EPROTO);
	offload->checksum_state=NETDEV_CHECKSUM_PARTIAL;
	offload->checksum_start=start;
	offload->checksum_offset=offset;
	offload->header_length=header_length;
	offload->gso_size=gso_size;
	offload->ecn=ecn;
	if(
		(offload->gso_type==NETDEV_GSO_UDPV4||offload->gso_type==NETDEV_GSO_UDPV6)&&
		(start!=layout.start||offset!=layout.offset||header_length!=start+VNET_UDP_HEADER)
	)RET(EPROTO);
	return 0;
}

int vnet_complete_rx_checksum(
	const virtio_net*net,const virtio_net_hdr*header,
	uint8_t*packet,size_t length
){
	uint16_t start,offset,checksum;
	uint8_t flags;
	if(unlikely(!net||!header||!packet))RET(EINVAL);
	flags=header->flags;
	if(header->gso_type!=VIRTIO_NET_HDR_GSO_NONE||
		(flags&~(VIRTIO_NET_HDR_F_NEEDS_CSUM|VIRTIO_NET_HDR_F_DATA_VALID))||
		(flags&(VIRTIO_NET_HDR_F_NEEDS_CSUM|VIRTIO_NET_HDR_F_DATA_VALID))==
			(VIRTIO_NET_HDR_F_NEEDS_CSUM|VIRTIO_NET_HDR_F_DATA_VALID))
		RET(EPROTO);
	if(!(flags&VIRTIO_NET_HDR_F_NEEDS_CSUM))return 0;
	if(!(net->vdev->features&BIT(VIRTIO_NET_F_GUEST_CSUM)))RET(EPROTO);
	start=vnet_le16(header->csum_start);
	offset=vnet_le16(header->csum_offset);
	if(start>length||offset>length-start||length-start-offset<2U)RET(EPROTO);
	checksum=vnet_checksum_finish(
		vnet_checksum_partial(packet+start,length-start,0)
	);
	vnet_checksum_write_be16(packet+start+offset,checksum);
	return 0;
}

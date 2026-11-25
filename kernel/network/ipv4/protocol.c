/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv4 INET backend, input handling, and raw endpoint registry.
 */

#define TAG "ipv4-protocol"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<sys/socket.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/ip_icmp.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/core/kernel.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/net/udp.h>
#include "ipv4-private.h"

static spinlock inet_socket_lock=spinlock_initiator;
static inet_endpoint*inet_sockets;
static size_t inet_socket_count;

static int ipv4_icmp_transport_error(
	const struct icmphdr*icmp,const void*quoted,size_t quoted_length,
	uint32_t ifindex
){
	struct iphdr embedded;
	inet_flow flow;
	inet_transport_error_info error;
	size_t header_length,transport_length;
	int error_code;
	uint16_t path_mtu=0;
	if(unlikely(!icmp||!quoted||quoted_length<sizeof(embedded)))return 0;
	if(icmp->type==ICMP_DEST_UNREACH)switch(icmp->code){
		case ICMP_NET_UNREACH:
		case ICMP_NET_UNKNOWN:
		case ICMP_NET_ANO:
		case ICMP_NET_UNR_TOS:error_code=ENETUNREACH;break;
		case ICMP_HOST_UNREACH:
		case ICMP_HOST_ANO:
		case ICMP_HOST_UNR_TOS:error_code=EHOSTUNREACH;break;
		case ICMP_PROT_UNREACH:error_code=ENOPROTOOPT;break;
		case ICMP_PORT_UNREACH:error_code=ECONNREFUSED;break;
		case ICMP_FRAG_NEEDED:
			error_code=EMSGSIZE;
			path_mtu=ntohs(icmp->un.frag.mtu);
			break;
		case ICMP_SR_FAILED:error_code=EOPNOTSUPP;break;
		case ICMP_HOST_UNKNOWN:error_code=EHOSTDOWN;break;
		case ICMP_HOST_ISOLATED:error_code=ENONET;break;
		case ICMP_PKT_FILTERED:error_code=EHOSTUNREACH;break;
		default:return 0;
	}else if(icmp->type==ICMP_PARAMETERPROB&&icmp->code==0){
		error_code=EPROTO;
	}else if(
		icmp->type==ICMP_TIME_EXCEEDED&&icmp->code<=ICMP_EXC_FRAGTIME
	)error_code=EHOSTUNREACH;
	else return 0;
	memcpy(&embedded,quoted,sizeof(embedded));
	if(embedded.version!=IPVERSION||embedded.ihl<5)return 0;
	header_length=(size_t)embedded.ihl*4U;
	if(header_length>quoted_length||quoted_length-header_length<2U*sizeof(in_port_t))return 0;
	if(!embedded.saddr||!embedded.daddr)return 0;
	transport_length=quoted_length-header_length;
	memzero(&flow,sizeof(flow));
	inet_address_set_ipv4(&flow.local.address,embedded.saddr);
	inet_address_set_ipv4(&flow.remote.address,embedded.daddr);
	flow.local.ifindex=ifindex;
	flow.remote.ifindex=ifindex;
	memcpy(&flow.local.port,(const uint8_t*)quoted+header_length,sizeof(flow.local.port));
	memcpy(&flow.remote.port,(const uint8_t*)quoted+header_length+sizeof(flow.remote.port),sizeof(flow.remote.port));
	error=(inet_transport_error_info){
		.error=error_code,
		.type=icmp->type,
		.code=icmp->code,
		.ifindex=ifindex,
		.path_mtu=path_mtu,
		.payload=(const uint8_t*)quoted+header_length,
		.length=transport_length,
	};
	return inet_transport_error(
		embedded.protocol,&flow,&error
	);
}

static int ipv4_inet_parse_address(
	const socket_address*address,bool allow_unspec,
	inet_endpoint_address*out
){
	struct sockaddr_in in;
	sa_family_t family;
	if(unlikely(!address||!out||address->length<sizeof(family)))RET(EINVAL);
	memzero(out,sizeof(*out));
	memcpy(&family,address->data,sizeof(family));
	if(allow_unspec&&family==AF_UNSPEC){
		out->address.family=AF_UNSPEC;
		return 0;
	}
	if(unlikely(family!=AF_INET))RET(EAFNOSUPPORT);
	if(unlikely(address->length<sizeof(in)))RET(EINVAL);
	memcpy(&in,address->data,sizeof(in));
	inet_address_set_ipv4(&out->address,in.sin_addr.s_addr);
	out->port=in.sin_port;
	return 0;
}

static void ipv4_inet_store_address(
	socket_address*address,const inet_endpoint_address*endpoint
){
	struct sockaddr_in in;
	if(!address||!endpoint)return;
	memzero(&in,sizeof(in));
	in.sin_family=AF_INET;
	in.sin_port=endpoint->port;
	if(endpoint->address.family==AF_INET)
		in.sin_addr.s_addr=endpoint->address.addr.v4;
	memzero(address,sizeof(*address));
	address->length=sizeof(in);
	memcpy(address->data,&in,sizeof(in));
}

static bool ipv4_inet_address_is_local(
	const inet_address*address,uint32_t ifindex
){
	net_device*dev;
	bool local;
	if(!address||address->family!=AF_INET)return false;
	if(!address->addr.v4)return true;
	if(!ifindex)return ipv4_address_is_local(address->addr.v4);
	dev=netdev_get_by_index(ifindex);
	if(!dev)return false;
	local=ipv4_address_on_device(dev,address->addr.v4);
	netdev_put(dev);
	return local;
}

static bool ipv4_inet_address_is_multicast(const inet_address*address){
	return address&&address->family==AF_INET&&
		IN_MULTICAST(ntohl(address->addr.v4));
}

static bool ipv4_inet_address_is_broadcast(
	const inet_address*address,uint32_t ifindex
){
	ipv4_address_entry*entry;
	bool broadcast;
	if(!address||address->family!=AF_INET)return false;
	broadcast=address->addr.v4==htonl(INADDR_BROADCAST);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry&&!broadcast;entry=entry->next)
		broadcast=entry->broadcast==address->addr.v4&&
			(!ifindex||entry->dev->ifindex==ifindex);
	spinlock_unlock(&ipv4_config_lock);
	return broadcast;
}

static int ipv4_inet_route(inet_flow*flow,inet_route*out,bool dont_route){
	ipv4_route_result route;
	net_device_info info;
	size_t selected_mtu;
	bool invalid;
	int r;
	invalid=!flow;
	if(!invalid)invalid=flow->remote.address.family!=AF_INET||!flow->remote.address.addr.v4;
	if(unlikely(invalid))RET(EDESTADDRREQ);
	if(flow->local.address.family==AF_UNSPEC)
		inet_address_set_ipv4(&flow->local.address,0);
	if(unlikely(flow->local.address.family!=AF_INET))RET(EAFNOSUPPORT);
	CHKRET(ipv4_route_lookup(
		flow->remote.address.addr.v4,flow->local.ifindex,dont_route,&route
	));
	if(flow->local.address.addr.v4){
		if(!ipv4_source_on_device(route.device,flow->local.address.addr.v4)){
			r=EADDRNOTAVAIL;
			goto done;
		}
	}else flow->local.address.addr.v4=route.source;
	flow->local.ifindex=route.device->ifindex;
	if((r=netdev_get_info(route.device,&info))!=0)goto done;
	selected_mtu=route.mtu?MIN((size_t)route.mtu,(size_t)info.mtu):info.mtu;
	if(unlikely(selected_mtu<=IPV4_HEADER_LENGTH)){
		r=EMSGSIZE;
		goto done;
	}
	if(out){
		out->path_mtu=selected_mtu;
		out->transport_mtu=MIN(selected_mtu,(size_t)UINT16_MAX)-
			IPV4_HEADER_LENGTH;
	}
	r=0;
	done:
	netdev_put(route.device);
	if(r)return SETERR(r);
	return 0;
}

static int ipv4_inet_checksum(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint16_t*out
){
	struct ipv4_pseudo_header{
		uint32_t source;
		uint32_t destination;
		uint8_t zero;
		uint8_t protocol;
		uint16_t length;
	}cdecl_attr_packed pseudo;
	uint32_t sum;
	bool invalid;
	if(unlikely(!flow||!out||(!data&&length)))RET(EINVAL);
	*out=0;
	invalid=flow->local.address.family!=AF_INET||flow->remote.address.family!=AF_INET;
	if(unlikely(invalid))RET(EAFNOSUPPORT);
	if(unlikely(length>UINT16_MAX))RET(EMSGSIZE);
	pseudo=(struct ipv4_pseudo_header){
		.source=flow->local.address.addr.v4,
		.destination=flow->remote.address.addr.v4,
		.protocol=protocol,
		.length=htons((uint16_t)length),
	};
	sum=inet_checksum_partial(&pseudo,sizeof(pseudo),0);
	*out=inet_checksum_finish(inet_checksum_partial(data,length,sum));
	return 0;
}

static int ipv4_inet_output(
	const inet_flow*flow,uint8_t protocol,const void*data,size_t length,
	uint8_t hop_limit,bool nonblock,bool allow_broadcast,bool dont_route,
	bool multicast_loop
){
	bool invalid=!flow;
	if(!invalid)invalid=flow->local.address.family!=AF_INET||flow->remote.address.family!=AF_INET;
	if(unlikely(invalid))RET(EAFNOSUPPORT);
	return ipv4_output_flow_loop(
		flow,protocol,data,length,hop_limit,nonblock,allow_broadcast,
		dont_route,multicast_loop
	);
}

static const inet_network_ops ipv4_inet_ops={
	.family=AF_INET,
	.parse_address=ipv4_inet_parse_address,
	.store_address=ipv4_inet_store_address,
	.is_local=ipv4_inet_address_is_local,
	.is_multicast=ipv4_inet_address_is_multicast,
	.is_broadcast=ipv4_inet_address_is_broadcast,
	.route=ipv4_inet_route,
	.checksum=ipv4_inet_checksum,
	.output=ipv4_inet_output,
	.ioctl=ipv4_ioctl,
};

int ipv4_backend_register(void){
	return inet_network_register(&ipv4_inet_ops);
}

static inet_endpoint*inet_endpoint_get(inet_endpoint*endpoint){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

void inet_packet_free(inet_packet*packet){
	free(packet);
}

void inet_endpoint_put(inet_endpoint*endpoint){
	list*node;
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	while((node=list_queue_pop(&endpoint->receive))){
		container_val(packet,node,inet_packet,node);
		inet_packet_free(packet);
	}
	free(endpoint);
}

inet_endpoint*inet_endpoint_new(int type,int protocol){
	inet_endpoint*endpoint;
	endpoint=zalloc(sizeof(*endpoint));
	if(unlikely(!endpoint))return NULL;
	atomic_set(&endpoint->refs,1);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->receive_lock,"inet-receive");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("inet-read");
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->type=type;
	endpoint->protocol=protocol;
	endpoint->ttl=IPDEFTTL;
	spinlock_lock(&inet_socket_lock);
	if(inet_socket_count>=IPV4_SOCKET_MAX){
		spinlock_unlock(&inet_socket_lock);
		free(endpoint);
		SETERR(ENFILE);
		return NULL;
	}
	endpoint->next=inet_sockets;
	inet_sockets=endpoint;
	inet_socket_count++;
	inet_endpoint_get(endpoint); /* protocol registry ownership */
	spinlock_unlock(&inet_socket_lock);
	return endpoint;
}

void inet_endpoint_remove(inet_endpoint*endpoint){
	inet_endpoint**at;
	bool removed=false;
	spinlock_lock(&inet_socket_lock);
	for(at=&inet_sockets;*at&&*at!=endpoint;at=&(*at)->next);
	if(*at){
		*at=endpoint->next;
		endpoint->next=NULL;
		inet_socket_count--;
		removed=true;
	}
	spinlock_unlock(&inet_socket_lock);
	if(removed)inet_endpoint_put(endpoint);
}

static int inet_enqueue(
	inet_endpoint*endpoint,uint32_t source,uint32_t local,uint32_t ifindex,
	uint8_t tos,uint8_t ttl,const void*data,size_t length
){
	inet_packet*packet;
	size_t charge;
	bool invalid=length>IPV4_SOCKET_BUFFER||length>SIZE_MAX-sizeof(*packet);
	if(unlikely(invalid))RET(EOVERFLOW);
	charge=sizeof(*packet)+length;
	if(unlikely(charge>IPV4_SOCKET_BUFFER))RET(ENOBUFS);
	packet=malloc(sizeof(*packet)+length);
	if(unlikely(!packet))RET(ENOMEM);
	packet->length=length;
	packet->source=source;
	packet->local=local;
	packet->ifindex=ifindex;
	packet->tos=tos;
	packet->ttl=ttl;
	if(length)memcpy(packet->data,data,length);
	spinlock_lock(&endpoint->lock);
	invalid=endpoint->closed||endpoint->queued_records>=IPV4_SOCKET_RECORD_MAX;
	invalid=invalid||endpoint->queued_bytes>IPV4_SOCKET_BUFFER-charge;
	if(invalid){
		spinlock_unlock(&endpoint->lock);
		free(packet);
		RET(endpoint->closed?EBADF:ENOBUFS);
	}
	list_queue_push(&endpoint->receive,&packet->node);
	endpoint->queued_bytes+=charge;
	endpoint->queued_records++;
	wait_queue_wake(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static void ipv4_deliver_raw(
	net_device*dev,const struct iphdr*header,const void*packet,
	size_t total,size_t header_length
){
	inet_endpoint**selected;
	inet_endpoint*endpoint;
	size_t count=0;
	size_t i;

	selected=malloc(sizeof(*selected)*IPV4_SOCKET_MAX);
	if(unlikely(!selected))return;
	spinlock_lock(&inet_socket_lock);
	for(endpoint=inet_sockets;endpoint;endpoint=endpoint->next){
		uint32_t bound_ifindex=0;
		bool matches;
		if(endpoint->protocol==IPPROTO_RAW)continue;
		if(endpoint->protocol!=header->protocol)continue;
		spinlock_lock(&endpoint->lock);
		if(endpoint->owner)
			bound_ifindex=__atomic_load_n(&endpoint->owner->bound_ifindex,__ATOMIC_ACQUIRE);
		matches=!endpoint->closed&&(!endpoint->local||endpoint->local==header->daddr);
		matches=matches&&(!endpoint->connected||endpoint->peer==header->saddr);
		matches=matches&&(!bound_ifindex||bound_ifindex==dev->ifindex);
		if(matches)selected[count++]=inet_endpoint_get(endpoint);
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&inet_socket_lock);
	for(i=0;i<count;i++){
		endpoint=selected[i];
		if(endpoint->type==SOCK_RAW)
			(void)inet_enqueue(
				endpoint,header->saddr,header->daddr,dev->ifindex,
				header->tos,header->ttl,
				packet,total
			);
		else (void)inet_enqueue(
			endpoint,header->saddr,header->daddr,dev->ifindex,
			header->tos,header->ttl,
			(const uint8_t*)packet+header_length,total-header_length
		);
		inet_endpoint_put(endpoint);
	}
	free(selected);
}

static bool ipv4_input_martian(net_device *dev, const struct iphdr *header)
{
	uint32_t source, destination;

	if (!dev || !header)
		return true;
	if (dev->type == ARPHRD_LOOPBACK)
		return false;
	source = ntohl(header->saddr);
	destination = ntohl(header->daddr);
	if ((source & UINT32_C(0xff000000)) == UINT32_C(0x7f000000) ||
	    (destination & UINT32_C(0xff000000)) == UINT32_C(0x7f000000))
		return true;
	if (IN_MULTICAST(source) || source == INADDR_BROADCAST)
		return true;
	if (ipv4_destination_broadcast(dev, header->saddr))
		return true;
	return ipv4_destination_unicast_local(header->saddr);
}

static int ipv4_input(
	net_device*dev,const void*packet,size_t length,const net_packet_info*packet_info
){
	struct iphdr header;
	size_t header_length,total;
	uint16_t fragments;
	bool invalid;
	if(unlikely(!dev||!packet||length<IPV4_HEADER_LENGTH))RET(EINVAL);
	memcpy(&header,packet,sizeof(header));
	if(unlikely(header.version!=IPVERSION||header.ihl<5))RET(EPROTO);
	header_length=(size_t)header.ihl*4;
	if(unlikely(header_length>length))RET(EPROTO);
	total=ntohs(header.tot_len);
	if(unlikely(total<header_length||total>length))RET(EPROTO);
	if(unlikely(internet_checksum(packet,header_length)!=0))RET(EBADMSG);
	if (unlikely(ipv4_input_martian(dev, &header)))
		RET(EPROTO);
	fragments=ntohs(header.frag_off);
	if(unlikely(fragments&(IP_MF|IP_OFFMASK))){
		uint8_t*reassembled=NULL;
		size_t reassembled_length=0;
		int r=ipv4_fragment_reassemble(
			dev,packet,&header,header_length,
			(const uint8_t*)packet+header_length,total-header_length,
			(size_t)(fragments&IP_OFFMASK)*8U,
			has_bit(fragments,IP_MF),&reassembled,&reassembled_length
		);
		if(r==EINPROGRESS)return 0;
		if(r)return r;
		r=ipv4_input(dev,reassembled,reassembled_length,NULL);
		free(reassembled);
		return r;
	}
	if(ipv4_destination_input_local(dev,header.daddr)){
		int r=ipv4_masquerade_input(dev,&header,packet,total,packet_info,true);
		if(r!=ENOPROTOOPT)return r;
	}else{
		inet_address group;
		bool joined=false;
		if(!IN_MULTICAST(ntohl(header.daddr)))
			return ipv4_masquerade_input(dev,&header,packet,total,packet_info,false);
		inet_address_set_ipv4(&group,header.daddr);
		if(header.protocol==IPPROTO_UDP)
			joined=udp_multicast_joined(dev,&group);
		if(!joined)RET(EHOSTUNREACH);
	}
	if(header.protocol==IPPROTO_ICMP){
		const void*icmp_packet=(const uint8_t*)packet+header_length;
		struct icmphdr icmp;
		size_t icmp_length=total-header_length;
		uint8_t*reply;
		invalid=icmp_length<sizeof(icmp)||internet_checksum(icmp_packet,icmp_length)!=0;
		if(unlikely(invalid))RET(EBADMSG);
		memcpy(&icmp,icmp_packet,sizeof(icmp));
		ipv4_deliver_raw(dev,&header,packet,total,header_length);
		(void)ipv4_icmp_transport_error(
			&icmp,(const uint8_t*)icmp_packet+sizeof(icmp),
			icmp_length-sizeof(icmp),dev->ifindex
		);
		invalid=icmp.type!=ICMP_ECHO||icmp.code!=0||!header.saddr;
		invalid=invalid||ipv4_destination_broadcast(dev,header.daddr)||IN_MULTICAST(ntohl(header.daddr));
		invalid=invalid||ipv4_destination_broadcast(dev,header.saddr)||IN_MULTICAST(ntohl(header.saddr));
		if(invalid)return 0;
		reply=malloc(icmp_length);
		if(unlikely(!reply))return 0;
		memcpy(reply,icmp_packet,icmp_length);
		((struct icmphdr*)reply)->type=ICMP_ECHOREPLY;
		((struct icmphdr*)reply)->checksum=0;
		((struct icmphdr*)reply)->checksum=internet_checksum(reply,icmp_length);
		(void)ipv4_output_ex(
			IPPROTO_ICMP,header.daddr,header.saddr,reply,icmp_length,
			IPDEFTTL,0,true,false,false
		);
		free(reply);
		return 0;
	}
	ipv4_deliver_raw(dev,&header,packet,total,header_length);
	{
		inet_packet_info info={
			.dev=dev,
			.ifindex=dev->ifindex,
			.hop_limit=header.ttl,
			.broadcast=ipv4_destination_broadcast(dev,header.daddr),
			.multicast=IN_MULTICAST(ntohl(header.daddr)),
		};
		if(packet_info&&packet_info->rx_segments>1){
			info.checksum_validated=packet_info->offload.checksum_state==NETDEV_CHECKSUM_VALIDATED;
			info.gro_size=packet_info->offload.gso_size;
		}
		int r;
		inet_address_set_ipv4(&info.source,header.saddr);
		inet_address_set_ipv4(&info.destination,header.daddr);
		inet_address_set_ipv4(
			&info.local_address,
			info.broadcast||info.multicast?
				(ipv4_device_primary_address(dev)?:header.daddr):header.daddr
		);
		r=inet_transport_receive(
			header.protocol,&info,
			(const uint8_t*)packet+header_length,total-header_length
		);
		if(r&&r!=ENOPROTOOPT)return r;
	}
	return 0;
}

static int ipv4_packet_receive(
	net_device*dev,uint16_t protocol,
	const void*packet,size_t length,const net_packet_info*packet_info,
	void*private
){
	(void)protocol;
	(void)private;
	if(packet_info&&(packet_info->outgoing||packet_info->packet_type==PACKET_OTHERHOST))return ENOPROTOOPT;
	return ipv4_input(dev,packet,length,packet_info);
}

static net_packet_handler ipv4_packet_handler={
	.protocol=ETH_P_IP,
	.receive=ipv4_packet_receive,
};

int ipv4_input_register(void){
	return net_packet_handler_register(&ipv4_packet_handler);
}

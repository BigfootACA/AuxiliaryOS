/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 raw-socket endpoints, addressing, and receive queues.
 */

#define TAG "ipv6-raw-endpoint"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<linux/ipv6.h>
#include<kernel/core/atomic.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/task/sync.h>
#include "ipv6-private.h"

spinlock ipv6_raw_lock=spinlock_initiator;
ipv6_raw_endpoint*ipv6_raw_sockets;
size_t ipv6_raw_socket_count;

ipv6_raw_endpoint*ipv6_raw_get(ipv6_raw_endpoint*endpoint){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

void ipv6_raw_packet_free(ipv6_raw_packet*packet){
	free(packet);
}

void ipv6_raw_put(ipv6_raw_endpoint*endpoint){
	list*node;
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	while((node=list_queue_pop(&endpoint->receive))){
		container_val(packet,node,ipv6_raw_packet,node);
		ipv6_raw_packet_free(packet);
	}
	free(endpoint);
}

ipv6_raw_endpoint*ipv6_raw_new(socket*owner,int protocol){
	ipv6_raw_endpoint*endpoint;
	endpoint=zalloc(sizeof(*endpoint));
	if(unlikely(!endpoint))return NULL;
	atomic_set(&endpoint->refs,1);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->receive_lock,"ipv6-raw-receive");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("ipv6-raw-read");
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->owner=owner;
	endpoint->type=owner->type;
	endpoint->protocol=protocol;
	/* Linux defaults IPV6_CHECKSUM to disabled for raw sockets. */
	endpoint->checksum_offset=-1;
	endpoint->hop_limit=64;
	spinlock_lock(&ipv6_raw_lock);
	if(ipv6_raw_socket_count>=IPV6_RAW_SOCKET_MAX){
		spinlock_unlock(&ipv6_raw_lock);
		free(endpoint);
		SETERR(ENFILE);
		return NULL;
	}
	endpoint->next=ipv6_raw_sockets;
	ipv6_raw_sockets=endpoint;
	ipv6_raw_socket_count++;
	ipv6_raw_get(endpoint);
	spinlock_unlock(&ipv6_raw_lock);
	return endpoint;
}

void ipv6_raw_remove(ipv6_raw_endpoint*endpoint){
	ipv6_raw_endpoint**at;
	bool removed=false;
	spinlock_lock(&ipv6_raw_lock);
	for(at=&ipv6_raw_sockets;*at&&*at!=endpoint;at=&(*at)->next);
	if(*at){
		*at=endpoint->next;
		endpoint->next=NULL;
		ipv6_raw_socket_count--;
		removed=true;
	}
	spinlock_unlock(&ipv6_raw_lock);
	if(removed)ipv6_raw_put(endpoint);
}

static int ipv6_raw_enqueue(
	ipv6_raw_endpoint*endpoint,const struct in6_addr*source,
	const struct in6_addr*destination,uint32_t ifindex,
	uint8_t hop_limit,const void*data,size_t length
){
	ipv6_raw_packet*packet;
	size_t charge;
	if(unlikely(
		!endpoint||!source||!destination||(!data&&length)||
		length>SIZE_MAX-sizeof(*packet)
	))RET(EINVAL);
	charge=sizeof(*packet)+length;
	if(unlikely(charge>IPV6_RAW_BUFFER))RET(ENOBUFS);
	packet=malloc(charge);
	if(unlikely(!packet))RET(ENOMEM);
	packet->source=*source;
	packet->destination=*destination;
	packet->ifindex=ifindex;
	packet->hop_limit=hop_limit;
	packet->length=length;
	if(length)memcpy(packet->data,data,length);
	spinlock_lock(&endpoint->lock);
	if(
		endpoint->closed||endpoint->queued_records>=IPV6_RAW_RECORD_MAX||
		endpoint->queued_bytes>IPV6_RAW_BUFFER-charge
	){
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

void ipv6_raw_deliver(
	net_device*dev,const struct ipv6hdr*header,uint8_t protocol,
	const void*payload,size_t length
){
	ipv6_raw_endpoint*selected[IPV6_RAW_SOCKET_MAX],*endpoint;
	size_t count=0;
	if(!dev||!header)return;
	spinlock_lock(&ipv6_raw_lock);
	for(endpoint=ipv6_raw_sockets;endpoint;endpoint=endpoint->next){
		uint32_t owner_ifindex=0;
		if(endpoint->protocol==IPPROTO_RAW)continue;
		if(endpoint->protocol!=protocol)continue;
		spinlock_lock(&endpoint->lock);
		if(endpoint->owner)
			owner_ifindex=__atomic_load_n(&endpoint->owner->bound_ifindex,__ATOMIC_ACQUIRE);
		if(
			!endpoint->closed&&
			(endpoint->protocol!=IPPROTO_ICMPV6||!length||
			 ICMP6_FILTER_WILLPASS(((const uint8_t*)payload)[0],&endpoint->filter))&&
			(ipv6_address_unspecified(&endpoint->local)||ipv6_address_equal(&endpoint->local,&header->daddr))&&
			(!endpoint->connected||ipv6_address_equal(&endpoint->peer,&header->saddr))&&
			(!endpoint->local_ifindex||endpoint->local_ifindex==dev->ifindex)&&
			(!endpoint->peer_ifindex||endpoint->peer_ifindex==dev->ifindex)&&
			(!owner_ifindex||owner_ifindex==dev->ifindex)
		)selected[count++]=ipv6_raw_get(endpoint);
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&ipv6_raw_lock);
	for(size_t i=0;i<count;i++){
		(void)ipv6_raw_enqueue(
			selected[i],&header->saddr,&header->daddr,dev->ifindex,
			header->hop_limit,payload,length
		);
		ipv6_raw_put(selected[i]);
	}
}

int ipv6_raw_address_parse(const socket_address*address,bool allow_unspec,struct sockaddr_in6*out){
	sa_family_t family;
	if(unlikely(!address||!out||address->length<sizeof(family)))RET(EINVAL);
	memcpy(&family,address->data,sizeof(family));
	if(allow_unspec&&family==AF_UNSPEC){
		memzero(out,sizeof(*out));
		return 1;
	}
	if(unlikely(family!=AF_INET6))RET(EAFNOSUPPORT);
	if(unlikely(address->length<sizeof(*out)))RET(EINVAL);
	memcpy(out,address->data,sizeof(*out));
	if(unlikely(out->sin6_port))RET(EINVAL);
	return 0;
}

void ipv6_raw_address_store(socket_address*address,const struct in6_addr*value,uint32_t ifindex){
	struct sockaddr_in6 in={
		.sin6_family=AF_INET6,
		.sin6_scope_id=ifindex,
	};
	if(value)in.sin6_addr=*value;
	memzero(address,sizeof(*address));
	address->length=sizeof(in);
	memcpy(address->data,&in,sizeof(in));
}

int ipv6_raw_release(socket*sock){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	list_queue packets=list_queue_initiator;
	list*node;
	if(!endpoint)return 0;
	sock->private=NULL;
	/* Serialize queue teardown with ipv6_raw_recvmsg's packet access. */
	(void)mutex_lock_uninterruptible(&endpoint->receive_lock);
	ipv6_raw_remove(endpoint);
	spinlock_lock(&endpoint->lock);
	endpoint->closed=true;
	endpoint->owner=NULL;
	packets=endpoint->receive;
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->queued_bytes=0;
	endpoint->queued_records=0;
	wait_queue_wake(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	while((node=list_queue_pop(&packets))){
		container_val(packet,node,ipv6_raw_packet,node);
		ipv6_raw_packet_free(packet);
	}
	mutex_unlock(&endpoint->receive_lock);
	ipv6_raw_put(endpoint);
	return 0;
}

int ipv6_raw_set_bound_ifindex(socket*sock,uint32_t ifindex){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	if(unlikely(!endpoint))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(
		ifindex&&
		((endpoint->local_ifindex&&endpoint->local_ifindex!=ifindex)||
		(endpoint->peer_ifindex&&endpoint->peer_ifindex!=ifindex))
	){
		spinlock_unlock(&endpoint->lock);
		RET(EINVAL);
	}
	spinlock_unlock(&endpoint->lock);
	__atomic_store_n(&sock->bound_ifindex,ifindex,__ATOMIC_RELEASE);
	return 0;
}

int ipv6_raw_bind(socket*sock,const socket_address*address){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_in6 in;
	net_device*dev=NULL;
	uint32_t owner_ifindex,ifindex;
	int r;
	if(unlikely(!endpoint))RET(EINVAL);
	CHKRET(ipv6_raw_address_parse(address,false,&in));
	owner_ifindex=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	ifindex=in.sin6_scope_id?:owner_ifindex;
	if(in.sin6_scope_id&&owner_ifindex&&in.sin6_scope_id!=owner_ifindex)RET(EINVAL);
	if(!ipv6_address_unspecified(&in.sin6_addr)){
		if(ifindex){
			if(!(dev=netdev_get_by_index(ifindex)))return errno?:ENODEV;
			r=ipv6_address_on_device(dev,&in.sin6_addr)?0:EADDRNOTAVAIL;
			netdev_put(dev);
			if(r)return SETERR(r);
		}else if(!ipv6_address_is_local(&in.sin6_addr))RET(EADDRNOTAVAIL);
	}
	spinlock_lock(&endpoint->lock);
	endpoint->local=in.sin6_addr;
	endpoint->local_ifindex=ifindex;
	spinlock_unlock(&endpoint->lock);
	return 0;
}

int ipv6_raw_connect(socket*sock,const socket_address*address,int flags){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_in6 in;
	uint32_t owner_ifindex,ifindex;
	int r;
	(void)flags;
	if(unlikely(!endpoint))RET(EINVAL);
	r=ipv6_raw_address_parse(address,true,&in);
	if(r!=0&&r!=1)return r;
	owner_ifindex=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	if(r==1||ipv6_address_unspecified(&in.sin6_addr)){
		spinlock_lock(&endpoint->lock);
		memzero(&endpoint->peer,sizeof(endpoint->peer));
		endpoint->peer_ifindex=0;
		endpoint->connected=false;
		spinlock_unlock(&endpoint->lock);
		spinlock_lock(&sock->lock);
		sock->state=SOCKET_UNCONNECTED;
		spinlock_unlock(&sock->lock);
		return 0;
	}
	ifindex=in.sin6_scope_id?:owner_ifindex;
	if(owner_ifindex&&in.sin6_scope_id&&owner_ifindex!=in.sin6_scope_id)RET(EINVAL);
	if(
		(ipv6_address_linklocal(&in.sin6_addr)||
		(ipv6_address_multicast(&in.sin6_addr)&&ipv6_multicast_scope(&in.sin6_addr)<=2))&&!ifindex
	)RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	endpoint->peer=in.sin6_addr;
	endpoint->peer_ifindex=ifindex;
	endpoint->connected=true;
	spinlock_unlock(&endpoint->lock);
	return 0;
}

int ipv6_raw_getname(socket*sock,socket_address*address,bool peer){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	struct in6_addr value;
	uint32_t ifindex;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(peer&&!endpoint->connected){
		spinlock_unlock(&endpoint->lock);
		RET(ENOTCONN);
	}
	value=peer?endpoint->peer:endpoint->local;
	ifindex=peer?endpoint->peer_ifindex:endpoint->local_ifindex;
	spinlock_unlock(&endpoint->lock);
	ipv6_raw_address_store(address,&value,ifindex);
	return 0;
}

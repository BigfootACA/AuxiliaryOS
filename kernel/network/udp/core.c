/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Internet User Datagram Protocol (RFC 768).
 */

#define TAG "udp"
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
#include<poll.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/tcp.h>
#include<netinet/udp.h>
#include<kernel/core/atomic.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/net/masquerade.h>
#include<kernel/task/poll.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/signal.h>
#include<kernel/net/socket.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/net/udp.h>
#include<kernel/net/random.h>
#include "udp-private.h"

spinlock udp_table_lock=spinlock_initiator;
udp_endpoint*udp_table[UDP_HASH_SIZE];
udp_endpoint*udp_registry;
static uint64_t udp_next_reuse_group;

unsigned udp_port_hash(in_port_t port){
	return ntohs(port)&(UDP_HASH_SIZE-1U);
}

uint32_t udp_endpoint_owner_ifindex(const udp_endpoint*endpoint){
	socket*owner=endpoint?endpoint->owner:NULL;
	return owner?__atomic_load_n(&owner->bound_ifindex,__ATOMIC_ACQUIRE):0;
}

int udp_ifindex_merge(uint32_t first,uint32_t second,uint32_t*out){
	if(unlikely(!out))RET(EINVAL);
	if(first&&second&&first!=second)RET(EINVAL);
	*out=first?:second;
	return 0;
}

/* endpoint->lock is held by the caller. */
int udp_endpoint_ifindex_locked(
	const udp_endpoint*endpoint,uint32_t*out
){
	if(unlikely(!endpoint))RET(EINVAL);
	return udp_ifindex_merge(
		udp_endpoint_owner_ifindex(endpoint),endpoint->bind_ifindex,out
	);
}

bool udp_address_overlap(
	const inet_address*first,const inet_address*second
){
	if(!first||!second||first->family!=second->family)return false;
	return inet_address_is_any(first)||inet_address_is_any(second)||
		inet_address_equal(first,second);
}

/*
 * An IPv6 binding only occupies the IPv4 port space when it is dual-stack
 * and is either the wildcard address or an IPv4-mapped address. Native IPv6
 * addresses never shadow an IPv4 binding.
 */
bool udp_binding_ipv4_address(
	const inet_address*address,bool v6_only,inet_address*ipv4
){
	uint32_t value;
	if(!address)return false;
	if(address->family==AF_INET){
		if(ipv4)*ipv4=*address;
		return true;
	}
	if(address->family!=AF_INET6||v6_only)return false;
	if(inet_address_is_any(address))value=0;
	else if(!inet_address_is_ipv4_mapped(address,&value))return false;
	if(ipv4)inet_address_set_ipv4(ipv4,value);
	return true;
}

/* IPv4-mapped IPv6 addresses live exclusively in the IPv4 port space. */
bool udp_binding_ipv6_address(
	const inet_address*address,inet_address*ipv6
){
	if(
		!address||address->family!=AF_INET6||
		inet_address_is_ipv4_mapped(address,NULL)
	)return false;
	if(ipv6)*ipv6=*address;
	return true;
}

bool udp_binding_overlap(
	const inet_address*first,bool first_v6_only,
	const inet_address*second,bool second_v6_only
){
	inet_address first_native,second_native;
	bool overlap;
	overlap=udp_binding_ipv4_address(first,first_v6_only,&first_native);
	overlap=overlap&&udp_binding_ipv4_address(second,second_v6_only,&second_native);
	overlap=overlap&&udp_address_overlap(&first_native,&second_native);
	if(overlap)return true;
	overlap=udp_binding_ipv6_address(first,&first_native);
	overlap=overlap&&udp_binding_ipv6_address(second,&second_native);
	return overlap&&udp_address_overlap(&first_native,&second_native);
}

bool udp_binding_wire_address(
	const udp_endpoint*endpoint,sa_family_t family,inet_address*address
){
	if(!endpoint||!address)return false;
	if(family==AF_INET)return udp_binding_ipv4_address(
		&endpoint->bind_address,endpoint->v6_only,address
	);
	if(family==AF_INET6)return udp_binding_ipv6_address(
		&endpoint->bind_address,address
	);
	return false;
}

int udp_flow_normalize_locked(
	const udp_endpoint*endpoint,inet_flow*flow
){
	uint32_t value;
	if(unlikely(!endpoint||!flow))return EINVAL;
	if(
		flow->remote.address.family==AF_INET6&&
		inet_address_is_ipv4_mapped(&flow->remote.address,&value)
	){
		if(endpoint->v6_only)return ENETUNREACH;
		inet_address_set_ipv4(&flow->remote.address,value);
		flow->remote.flowinfo=0;
		flow->remote.ifindex=0;
	}
	if(flow->remote.address.family!=AF_INET)return 0;
	if(endpoint->bind_address.family!=AF_INET6)return
		flow->local.address.family==AF_INET?0:EAFNOSUPPORT;
	if(endpoint->v6_only)return ENETUNREACH;
	if(
		flow->local.address.family==AF_UNSPEC||
		inet_address_is_any(&flow->local.address)
	){
		inet_address_set_ipv4(&flow->local.address,0);
		return 0;
	}
	if(flow->local.address.family==AF_INET)return 0;
	if(!inet_address_is_ipv4_mapped(&flow->local.address,&value))
		return EAFNOSUPPORT;
	inet_address_set_ipv4(&flow->local.address,value);
	return 0;
}

uint32_t udp_flow_hash(const inet_flow*flow,uint32_t ifindex){
	uint32_t hash=UINT32_C(2166136261);
	const uint8_t*bytes;
	size_t length;
	if(!flow)return 0;
	hash=(hash^(uint8_t)(flow->local.port>>8))*UINT32_C(16777619);
	hash=(hash^(uint8_t)flow->local.port)*UINT32_C(16777619);
	hash=(hash^(uint8_t)(flow->remote.port>>8))*UINT32_C(16777619);
	hash=(hash^(uint8_t)flow->remote.port)*UINT32_C(16777619);
	if(flow->local.address.family==AF_INET){
		bytes=(const uint8_t*)&flow->local.address.addr.v4;
		length=sizeof(flow->local.address.addr.v4);
	}else{
		bytes=flow->local.address.addr.v6;
		length=sizeof(flow->local.address.addr.v6);
	}
	for(size_t i=0;i<length;i++)hash=(hash^bytes[i])*UINT32_C(16777619);
	if(flow->remote.address.family==AF_INET){
		bytes=(const uint8_t*)&flow->remote.address.addr.v4;
		length=sizeof(flow->remote.address.addr.v4);
	}else{
		bytes=flow->remote.address.addr.v6;
		length=sizeof(flow->remote.address.addr.v6);
	}
	for(size_t i=0;i<length;i++)hash=(hash^bytes[i])*UINT32_C(16777619);
	for(size_t i=0;i<sizeof(ifindex);i++)
		hash=(hash^((const uint8_t*)&ifindex)[i])*UINT32_C(16777619);
	return hash;
}

udp_endpoint*udp_endpoint_get(udp_endpoint*endpoint){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

void udp_packet_free(udp_packet*packet){
	free(packet);
}

void udp_endpoint_put(udp_endpoint*endpoint){
	list*node;
	udp_membership*membership;
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	while((node=list_queue_pop(&endpoint->receive))){
		container_val(packet,node,udp_packet,node);
		udp_packet_free(packet);
	}
	while((membership=endpoint->memberships)){
		endpoint->memberships=membership->next;
		netdev_put(membership->dev);
		free(membership);
	}
	free(endpoint);
}

udp_endpoint*udp_endpoint_new(socket*owner){
	udp_endpoint*endpoint;
	if(unlikely(!owner))EPRET(EINVAL);
	endpoint=zalloc(sizeof(*endpoint));
	if(unlikely(!endpoint))return NULL;
	atomic_set(&endpoint->refs,1);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->state_lock,"udp-state");
	mutex_init(&endpoint->receive_lock,"udp-receive");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("udp-read");
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->owner=owner;
	endpoint->receive_limit=UDP_RECEIVE_BUFFER;
	endpoint->send_limit=UDP_SEND_BUFFER;
	endpoint->bind_address.family=(sa_family_t)owner->domain;
	endpoint->source_address=endpoint->bind_address;
	endpoint->flow.local.address=endpoint->source_address;
	endpoint->flow.pmtudisc=IP_PMTUDISC_WANT;
	/* Linux defaults AF_INET6 datagram sockets to dual-stack operation. */
	endpoint->v6_only=false;
	endpoint->hop_limit=owner->domain==AF_INET6?64:IPDEFTTL;
	endpoint->multicast_hop_limit=1;
	endpoint->multicast_loop=true;
	spinlock_lock(&udp_table_lock);
	endpoint->registry_next=udp_registry;
	udp_registry=endpoint;
	spinlock_unlock(&udp_table_lock);
	return endpoint;
}

bool udp_reuseport_uid_equal(
	const udp_endpoint*first,const udp_endpoint*second
){
	if(!first||!second)return false;
	if(!first->owner||!second->owner)
		return !first->owner&&!second->owner;
	return first->owner->creator_uid==second->owner->creator_uid;
}

bool udp_port_in_use_locked(in_port_t port){
	udp_endpoint*other;
	for(other=udp_table[udp_port_hash(port)];other;other=other->hash_next)
		if(other->flow.local.port==port)return true;
	return false;
}

static bool udp_bind_conflict_reuse_locked(
	udp_endpoint*endpoint,const inet_address*address,in_port_t port,
	uint32_t ifindex,bool allow_reuse
){
	udp_endpoint*other;
	inet_address native;
	if(udp_binding_ipv4_address(address,endpoint->v6_only,&native)&&
	   ipv4_masquerade_port_reserved(IPPROTO_UDP,port))return true;
	for(other=udp_table[udp_port_hash(port)];other;other=other->hash_next){
		uint32_t other_ifindex=0;
		bool conflict=false;
		if(other==endpoint)continue;
		spinlock_lock(&other->lock);
		if(udp_endpoint_ifindex_locked(other,&other_ifindex)!=0){
			spinlock_unlock(&other->lock);
			return true;
		}
		bool reuse=allow_reuse&&(
			(endpoint->reuse_address&&other->reuse_address)||
			(endpoint->reuse_port&&other->reuse_port&&
			 udp_reuseport_uid_equal(endpoint,other))
		);
		if(
			other->bound&&!other->closed&&other->flow.local.port==port&&
			udp_binding_overlap(
				address,endpoint->v6_only,
				&other->bind_address,other->v6_only
			)&&
			(!ifindex||!other_ifindex||ifindex==other_ifindex)&&!reuse
		)conflict=true;
		spinlock_unlock(&other->lock);
		if(conflict)return true;
	}
	return false;
}

bool udp_bind_conflict_locked(
	udp_endpoint*endpoint,const inet_address*address,in_port_t port,uint32_t ifindex
){
	return udp_bind_conflict_reuse_locked(endpoint,address,port,ifindex,true);
}

/* The table and endpoint locks protect group attachment and receive lookup. */
void udp_reuseport_attach_locked(udp_endpoint*endpoint){
	uint32_t ifindex;
	endpoint->reuse_group=0;
	if(!endpoint->reuse_port||!endpoint->owner||
	   udp_endpoint_ifindex_locked(endpoint,&ifindex))return;
	for(udp_endpoint*other=udp_table[udp_port_hash(endpoint->flow.local.port)];other;other=other->hash_next){
		uint32_t other_ifindex;
		if(other==endpoint)continue;
		spinlock_lock(&other->lock);
		if(other->bound&&!other->closed&&other->reuse_port&&
		   udp_reuseport_uid_equal(endpoint,other)&&
		   other->flow.local.port==endpoint->flow.local.port&&other->v6_only==endpoint->v6_only&&
		   inet_address_equal(&other->bind_address,&endpoint->bind_address)&&
		   !udp_endpoint_ifindex_locked(other,&other_ifindex)&&ifindex==other_ifindex){
			if(!other->reuse_group){
				if(!++udp_next_reuse_group)++udp_next_reuse_group;
				other->reuse_group=udp_next_reuse_group;
			}
			endpoint->reuse_group=other->reuse_group;
		}
		spinlock_unlock(&other->lock);
		if(endpoint->reuse_group)return;
	}
	if(!++udp_next_reuse_group)++udp_next_reuse_group;
	endpoint->reuse_group=udp_next_reuse_group;
}

int udp_reuse_port_set(udp_endpoint*endpoint,bool enable){
	udp_endpoint*other;
	uint32_t endpoint_ifindex=0;
	bool conflict=false;
	if(unlikely(!endpoint))RET(EINVAL);
	spinlock_lock(&udp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(!enable||!endpoint->bound||endpoint->closed)goto done;
	if(udp_endpoint_ifindex_locked(endpoint,&endpoint_ifindex)!=0){
		conflict=true;
		goto done;
	}
	for(other=udp_table[udp_port_hash(endpoint->flow.local.port)];other;
	    other=other->hash_next){
		uint32_t other_ifindex=0;
		if(other==endpoint)continue;
		spinlock_lock(&other->lock);
		if(other->bound&&!other->closed&&other->reuse_port&&
		   other->flow.local.port==endpoint->flow.local.port&&
		   udp_binding_overlap(
			&endpoint->bind_address,endpoint->v6_only,
			&other->bind_address,other->v6_only
		   )&&
		   udp_endpoint_ifindex_locked(other,&other_ifindex)==0&&
		   (!endpoint_ifindex||!other_ifindex||
		    endpoint_ifindex==other_ifindex)&&
		   !udp_reuseport_uid_equal(endpoint,other))
			conflict=true;
		spinlock_unlock(&other->lock);
		if(conflict)break;
	}
done:
	if(!conflict)endpoint->reuse_port=enable;
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&udp_table_lock);
	return conflict?EADDRINUSE:0;
}

void udp_bind_source_select(
	const inet_address*address,uint32_t ifindex,inet_address*out
){
	inet_address native;
	if(!out)return;
	if(!address){
		memzero(out,sizeof(*out));
		return;
	}
	*out=*address;
	native=*address;
	(void)udp_binding_ipv4_address(address,false,&native);
	if(!inet_address_is_local(&native,ifindex)&&(inet_address_is_multicast(&native)||inet_address_is_broadcast(&native,ifindex)))
		memzero(&out->addr,sizeof(out->addr));
}

/* udp_table_lock and endpoint->lock are held by the caller. */
int udp_bind_port_locked(
	udp_endpoint*endpoint,const inet_address*address,in_port_t requested,
	uint32_t bind_ifindex,uint32_t effective_ifindex
){
	in_port_t port=requested;
	unsigned attempts=1;
	uint16_t candidate = 0;
	if(unlikely(endpoint->bound))RET(EINVAL);
	if(!port){
		attempts=UDP_EPHEMERAL_LAST-UDP_EPHEMERAL_FIRST+1U;
		candidate = net_random_range(UDP_EPHEMERAL_FIRST,
					     UDP_EPHEMERAL_LAST);
#ifdef CONFIG_FULL_SELFTEST
		if(endpoint->test_ephemeral_first)candidate=endpoint->test_ephemeral_first;
		if(endpoint->test_ephemeral_attempts)attempts=endpoint->test_ephemeral_attempts;
#endif
	}
	while(attempts--){
		bool conflict;
		if (!port)
			port = htons(candidate);
		/* Automatic UDP allocation never shares, unlike Linux REUSEADDR. */
		conflict=udp_bind_conflict_reuse_locked(
			endpoint,address,port,effective_ifindex,requested!=0
		);
		if(!conflict)break;
		if(requested)RET(EADDRINUSE);
		port=0;
		if (candidate == UDP_EPHEMERAL_LAST)
			candidate = UDP_EPHEMERAL_FIRST;
		else
			candidate++;
	}
	if(!port)RET(EADDRINUSE);
	endpoint->bind_address=*address;
	udp_bind_source_select(address,effective_ifindex,&endpoint->source_address);
	endpoint->flow.local.address=endpoint->source_address;
	endpoint->flow.local.port=port;
	endpoint->flow.local.ifindex=effective_ifindex;
	endpoint->bind_ifindex=bind_ifindex;
	udp_reuseport_attach_locked(endpoint);
	udp_endpoint**at=&udp_table[udp_port_hash(port)];
	if(endpoint->reuse_port&&endpoint->bind_address.family==AF_INET6)
		while(*at)at=&(*at)->hash_next;
	endpoint->hash_next=*at;
	*at=endpoint;
	udp_endpoint_get(endpoint);
	endpoint->bound=true;
	return 0;
}

void udp_table_remove_locked(udp_endpoint*endpoint){
	udp_endpoint**at;
	if(!endpoint||!endpoint->bound)return;
	for(
		at=&udp_table[udp_port_hash(endpoint->flow.local.port)];
		*at&&*at!=endpoint;
		at=&(*at)->hash_next
	);
	if(*at)*at=endpoint->hash_next;
	endpoint->hash_next=NULL;
	endpoint->reuse_group=0;
	endpoint->bound=false;
	udp_endpoint_put(endpoint);
}

int udp_autobind(udp_endpoint*endpoint,uint32_t ifindex){
	uint32_t effective_ifindex=0;
	int r=0;
	spinlock_lock(&udp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else{
		r=udp_ifindex_merge(ifindex,endpoint->bind_ifindex,&effective_ifindex);
		if(!r&&!endpoint->bound)r=udp_bind_port_locked(
			endpoint,&endpoint->bind_address,0,endpoint->bind_ifindex,
			effective_ifindex
		);
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&udp_table_lock);
	if(r)return SETERR(r);
	return 0;
}

void udp_set_data_ready(socket*sock,void(*ready)(void*),void*data){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	if(!endpoint||sock->protocol!=IPPROTO_UDP||
	   (sock->domain!=AF_INET&&sock->domain!=AF_INET6))return;
	spinlock_lock(&endpoint->lock);
	endpoint->data_ready=ready;
	endpoint->data_ready_arg=data;
	if(ready&&endpoint->queued_records)ready(data);
	spinlock_unlock(&endpoint->lock);
}

int udp_packet_enqueue(
	udp_endpoint*endpoint,const inet_flow*flow,const inet_address*local_address,
	uint8_t hop_limit,
	const void*data,size_t length
){
	udp_packet*packet=NULL;
	size_t charge;
	if(
		unlikely(
			!endpoint||!flow||(!data&&length)||
			length>SIZE_MAX-sizeof(*packet)
		)
	)RET(EINVAL);
	charge=sizeof(*packet)+length;
	packet=malloc(charge);
	if(unlikely(!packet))RET(ENOMEM);
	packet->flow=*flow;
	packet->local_address=local_address&&local_address->family!=AF_UNSPEC?
		*local_address:flow->local.address;
	packet->hop_limit=hop_limit;
	packet->length=length;
	if(length)memcpy(packet->data,data,length);
	spinlock_lock(&endpoint->lock);
	if(
		endpoint->closed||endpoint->read_shutdown||
		endpoint->queued_records>=UDP_RECORD_MAX||
		charge>endpoint->receive_limit||
		endpoint->queued_bytes>endpoint->receive_limit-charge
	){
		int r=endpoint->closed||endpoint->read_shutdown?ECONNREFUSED:ENOBUFS;
		if(r==ENOBUFS&&endpoint->drops<UINT_MAX)endpoint->drops++;
		spinlock_unlock(&endpoint->lock);
		free(packet);
		return SETERR(r);
	}
	list_queue_push(&endpoint->receive,&packet->node);
	endpoint->queued_bytes+=charge;
	endpoint->queued_records++;
	wait_queue_wake(&endpoint->read_wait);
	if(endpoint->data_ready)endpoint->data_ready(endpoint->data_ready_arg);
	spinlock_unlock(&endpoint->lock);
	return 0;
}

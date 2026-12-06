/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * UDP socket endpoint lifecycle, bind, connect, and naming operations.
 */

#define TAG "udp-endpoint"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<kernel/net/inet.h>
#include<kernel/net/socket.h>
#include "udp-private.h"
#include<kernel/ns/capable.h>

int udp_release(socket*sock){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	list_queue packets=list_queue_initiator;
	udp_membership*memberships=NULL,*membership;
	udp_endpoint**registry_at;
	list*node;
	if(!endpoint)return 0;
	sock->private=NULL;
	spinlock_lock(&udp_table_lock);
	spinlock_lock(&endpoint->lock);
	udp_table_remove_locked(endpoint);
	for(registry_at=&udp_registry;*registry_at&&*registry_at!=endpoint;registry_at=&(*registry_at)->registry_next);
	if(*registry_at)*registry_at=endpoint->registry_next;
	endpoint->registry_next=NULL;
	memberships=endpoint->memberships;
	endpoint->memberships=NULL;
	endpoint->closed=true;
	endpoint->read_shutdown=true;
	endpoint->write_shutdown=true;
	endpoint->owner=NULL;
	wait_queue_wake(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&udp_table_lock);
	(void)mutex_lock_uninterruptible(&endpoint->receive_lock);
	spinlock_lock(&endpoint->lock);
	packets=endpoint->receive;
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->queued_bytes=0;
	endpoint->queued_records=0;
	spinlock_unlock(&endpoint->lock);
	mutex_unlock(&endpoint->receive_lock);
	while((node=list_queue_pop(&packets))){
		container_val(packet,node,udp_packet,node);
		udp_packet_free(packet);
	}
	while((membership=memberships)){
		memberships=membership->next;
		(void)netdev_change_rx_mode(membership->dev,NETDEV_F_ALLMULTI,-1);
		netdev_put(membership->dev);
		free(membership);
	}
	udp_endpoint_put(endpoint);
	return 0;
}

static bool udp_address_bindable(const inet_address*address,uint32_t ifindex){
	inet_address native;
	uint32_t ipv4;
	if(!address)return false;
	native=*address;
	if(inet_address_is_ipv4_mapped(address,&ipv4))inet_address_set_ipv4(&native,ipv4);
	if(inet_address_is_any(&native)||inet_address_is_local(&native,ifindex))return true;
	return inet_address_is_multicast(&native)||inet_address_is_broadcast(&native,ifindex);
}

int udp_set_bound_ifindex(socket*sock,uint32_t ifindex){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	int r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	CHKRET(mutex_lock(&endpoint->state_lock));
	spinlock_lock(&udp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else{
		uint32_t effective_ifindex;
		r=udp_ifindex_merge(ifindex,endpoint->bind_ifindex,&effective_ifindex);
		if(!r&&endpoint->bound&&!udp_address_bindable(&endpoint->bind_address,effective_ifindex))r=EADDRNOTAVAIL;
		else if(
			!r&&endpoint->bound&&
			udp_bind_conflict_locked(endpoint,&endpoint->bind_address,endpoint->flow.local.port,effective_ifindex)
		)r=EADDRINUSE;
		if(!r){
			uint32_t old_ifindex=endpoint->flow.local.ifindex;
			endpoint->flow.local.ifindex=effective_ifindex;
			if(endpoint->bound){
				udp_bind_source_select(&endpoint->bind_address,effective_ifindex,&endpoint->source_address);
				if(!endpoint->connected)endpoint->flow.local.address=endpoint->source_address;
			}
			__atomic_store_n(&sock->bound_ifindex,ifindex,__ATOMIC_RELEASE);
			if(endpoint->bound&&old_ifindex!=effective_ifindex)
				udp_reuseport_attach_locked(endpoint);
		}
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&udp_table_lock);
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}

int udp_bind(socket*sock,const socket_address*address){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	inet_endpoint_address local;
	uint32_t ifindex;
	int r;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	CHKRET(inet_address_parse((sa_family_t)sock->domain,address,false,&local));
	r=udp_ifindex_merge(local.ifindex,__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE),&ifindex);
	if(r)return r;
	if(!udp_address_bindable(&local.address,ifindex))RET(EADDRNOTAVAIL);
	if(local.port&&ntohs(local.port)<1024&&
	   /* usersns: namespace-local; this port belongs to the net namespace. */
	   !ns_capable(NULL,NS_CAP_NET_BIND_SERVICE))
		RET(EACCES);
	CHKRET(mutex_lock(&endpoint->state_lock));
	spinlock_lock(&udp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(endpoint->v6_only&&inet_address_is_ipv4_mapped(&local.address,NULL))r=EINVAL;
	else{
		r=udp_bind_port_locked(endpoint,&local.address,local.port,local.ifindex,ifindex);
		if(!r)endpoint->explicit_port=local.port!=0;
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&udp_table_lock);
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}

int udp_connect(socket*sock,const socket_address*address,int flags){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	inet_endpoint_address remote;
	inet_flow flow;
	inet_route route;
	uint32_t ifindex;
	bool broadcast,dont_route;
	int r=0;
	(void)flags;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	CHKRET(inet_address_parse((sa_family_t)sock->domain,address,true,&remote));
	CHKRET(mutex_lock(&endpoint->state_lock));
	if(remote.address.family==AF_UNSPEC){
		spinlock_lock(&udp_table_lock);
		spinlock_lock(&endpoint->lock);
		if(endpoint->closed)r=EBADF;
		else{
			endpoint->connected=false;
			memzero(&endpoint->flow.remote,sizeof(endpoint->flow.remote));
			/* Linux drops the transient route selection and device binding
			 * when AF_UNSPEC breaks a datagram association. Keep only an
			 * explicitly bound local address. */
			endpoint->source_address=endpoint->bind_address;
			endpoint->flow.local.address=endpoint->source_address;
			endpoint->flow.local.ifindex=0;
			endpoint->bind_ifindex=0;
			__atomic_store_n(&sock->bound_ifindex,0,__ATOMIC_RELEASE);
			if(endpoint->bound&&!endpoint->explicit_port){
				udp_table_remove_locked(endpoint);
				endpoint->flow.local.port=0;
			}
			endpoint->connected_autobind=false;
		}
		spinlock_unlock(&endpoint->lock);
		spinlock_unlock(&udp_table_lock);
		if(r)goto done;
		spinlock_lock(&sock->lock);
		sock->state=SOCKET_UNCONNECTED;
		spinlock_unlock(&sock->lock);
		goto done;
	}
	if(!remote.port){
		r=EINVAL;
		goto done;
	}
	ifindex=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	{
		bool was_bound;
		spinlock_lock(&endpoint->lock);
		was_bound=endpoint->bound;
		spinlock_unlock(&endpoint->lock);
		if((r=udp_autobind(endpoint,ifindex))!=0)goto done;
		if(!was_bound){
			spinlock_lock(&endpoint->lock);
			endpoint->connected_autobind=true;
			spinlock_unlock(&endpoint->lock);
		}
	}
	spinlock_lock(&endpoint->lock);
	flow=endpoint->flow;
	flow.local.address=endpoint->source_address;
	r=udp_ifindex_merge(ifindex,endpoint->bind_ifindex,&flow.local.ifindex);
	if(r){
		spinlock_unlock(&endpoint->lock);
		goto done;
	}
	flow.remote=remote;
	r=udp_flow_normalize_locked(endpoint,&flow);
	broadcast=endpoint->broadcast;
	dont_route=endpoint->dont_route;
	spinlock_unlock(&endpoint->lock);
	if(r)goto done;
	if((r=inet_flow_route(&flow,&route,dont_route))!=0)goto done;
	if(inet_address_is_broadcast(&flow.remote.address,flow.local.ifindex)&&!broadcast){
		r=EACCES;
		goto done;
	}
	spinlock_lock(&udp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else{
		endpoint->flow=flow;
		endpoint->connected=true;
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&udp_table_lock);
	done:
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}

int udp_getname(socket*sock,socket_address*address,bool peer){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	inet_endpoint_address result;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(peer&&!endpoint->connected){
		spinlock_unlock(&endpoint->lock);
		RET(ENOTCONN);
	}
	result=peer?endpoint->flow.remote:endpoint->flow.local;
	if(!peer){
		uint32_t bound_ifindex=udp_endpoint_owner_ifindex(endpoint);
		if(!endpoint->connected||!inet_address_is_any(&endpoint->bind_address))result.address=endpoint->bind_address;
		if(bound_ifindex)result.ifindex=bound_ifindex;
	}
	spinlock_unlock(&endpoint->lock);
	inet_endpoint_present((sa_family_t)sock->domain,&result);
	inet_address_store(address,&result);
	if(address->length)return 0;
	return SETERR(EAFNOSUPPORT);
}

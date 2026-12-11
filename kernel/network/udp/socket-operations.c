/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * UDP socket options, shutdown, creation, snapshots, and registration.
 */

#define TAG "udp-socket-operations"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<poll.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/tcp.h>
#include<netinet/udp.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/net/socket.h>
#include<kernel/net/udp.h>
#include "udp-private.h"

static int udp_setsockopt(socket*sock,int level,int option,const socket_buffer*value){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	int number,r;
	if(unlikely(!endpoint||!value))RET(EINVAL);
	if(level==SOL_IP){
		if(sock->domain!=AF_INET)RET(ENOPROTOOPT);
		switch(option){
			case IP_MULTICAST_IF:
			case IP_MULTICAST_TTL:
			case IP_MULTICAST_LOOP:
			case IP_ADD_MEMBERSHIP:
			case IP_DROP_MEMBERSHIP:
				return udp_multicast_setsockopt(
					sock,level,option,value
				);
			case IP_TOS:
				if((r=udp_option_read_int(value,&number))!=0)return r;
				if(number<0||number>UINT8_MAX)RET(EINVAL);
				spinlock_lock(&endpoint->lock);
				endpoint->flow.tos=(uint8_t)number;
				endpoint->flow.output_options=true;
				spinlock_unlock(&endpoint->lock);
				return 0;
			case IP_MTU_DISCOVER:
				if((r=udp_option_read_int(value,&number))!=0)return r;
				if(number<IP_PMTUDISC_DONT||number>IP_PMTUDISC_OMIT)RET(EINVAL);
				spinlock_lock(&endpoint->lock);
				endpoint->flow.pmtudisc=(uint8_t)number;
				endpoint->flow.output_options=true;
				spinlock_unlock(&endpoint->lock);
				return 0;
			case IP_TTL:
				if((r=udp_option_read_hop_limit(value,&number))!=0)return r;
				if(number==-1)number=IPDEFTTL;
				else if(number<1||number>255)RET(EINVAL);
				spinlock_lock(&endpoint->lock);
				endpoint->hop_limit=(uint8_t)number;
				spinlock_unlock(&endpoint->lock);
				return 0;
			case IP_PKTINFO:
			case IP_RECVTTL:
				if((r=udp_option_read_int(value,&number))!=0)return r;
				spinlock_lock(&endpoint->lock);
				if(option==IP_PKTINFO)endpoint->recv_pktinfo=number!=0;
				else endpoint->recv_hop_limit=number!=0;
				spinlock_unlock(&endpoint->lock);
				return 0;
			default:RET(ENOPROTOOPT);
		}
	}
	if(level==SOL_IPV6){
		if(sock->domain!=AF_INET6)RET(ENOPROTOOPT);
		switch(option){
			case IPV6_MULTICAST_IF:
			case IPV6_MULTICAST_HOPS:
			case IPV6_MULTICAST_LOOP:
			case IPV6_ADD_MEMBERSHIP:
			case IPV6_DROP_MEMBERSHIP:
				return udp_multicast_setsockopt(
					sock,level,option,value
				);
			case IPV6_TCLASS:
				if((r=udp_option_read_int(value,&number))!=0)return r;
				if(number<0||number>UINT8_MAX)RET(EINVAL);
				spinlock_lock(&endpoint->lock);
				endpoint->flow.traffic_class=(uint8_t)number;
				endpoint->flow.output_options=true;
				spinlock_unlock(&endpoint->lock);
				return 0;
			case IPV6_MTU_DISCOVER:
				if((r=udp_option_read_int(value,&number))!=0)return r;
				if(number<IP_PMTUDISC_DONT||number>IP_PMTUDISC_OMIT)RET(EINVAL);
				spinlock_lock(&endpoint->lock);
				endpoint->flow.pmtudisc=(uint8_t)number;
				endpoint->flow.output_options=true;
				spinlock_unlock(&endpoint->lock);
				return 0;
			case IPV6_UNICAST_HOPS:
				if((r=udp_option_read_hop_limit(value,&number))!=0)return r;
				if(number==-1)number=64;
				else if(number<0||number>255)RET(EINVAL);
				spinlock_lock(&endpoint->lock);
				endpoint->hop_limit=(uint8_t)number;
				spinlock_unlock(&endpoint->lock);
				return 0;
			case IPV6_RECVPKTINFO:
			case IPV6_2292PKTINFO:
			case IPV6_RECVHOPLIMIT:
				if((r=udp_option_read_int(value,&number))!=0)return r;
				spinlock_lock(&endpoint->lock);
				if(option==IPV6_RECVPKTINFO||option==IPV6_2292PKTINFO)
					endpoint->recv_pktinfo=number!=0;
				else endpoint->recv_hop_limit=number!=0;
				spinlock_unlock(&endpoint->lock);
				return 0;
			case IPV6_V6ONLY:
				if((r=udp_option_read_int(value,&number))!=0)return r;
				spinlock_lock(&endpoint->lock);
				if(endpoint->bound||endpoint->connected)r=EINVAL;
				else endpoint->v6_only=number!=0;
				spinlock_unlock(&endpoint->lock);
				if(r)return SETERR(r);
				return 0;
			default:RET(ENOPROTOOPT);
		}
	}
	if(level==SOL_UDP){
		if(sock->domain!=AF_INET6||
			(option!=UDP_NO_CHECK6_TX&&option!=UDP_NO_CHECK6_RX)
		)RET(ENOPROTOOPT);
		if((r=udp_option_read_int(value,&number))!=0)return r;
		spinlock_lock(&endpoint->lock);
		if(option==UDP_NO_CHECK6_TX)endpoint->no_check6_tx=number!=0;
		else endpoint->no_check6_rx=number!=0;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(level!=SOL_SOCKET)RET(ENOPROTOOPT);
	if((r=udp_option_read_int(value,&number))!=0)return r;
	if(option==SO_REUSEPORT)
		return udp_reuse_port_set(endpoint,number!=0);
	spinlock_lock(&endpoint->lock);
	switch(option){
		case SO_BROADCAST:endpoint->broadcast=number!=0;break;
		case SO_DONTROUTE:endpoint->dont_route=number!=0;break;
		case SO_NO_CHECK:
			if(sock->domain!=AF_INET){
				spinlock_unlock(&endpoint->lock);
				RET(ENOPROTOOPT);
			}
			endpoint->no_check=number!=0;
			break;
		case SO_REUSEADDR:endpoint->reuse_address=number!=0;break;
		case SO_RCVBUF:endpoint->receive_limit=udp_buffer_size(number);break;
		case SO_SNDBUF:endpoint->send_limit=udp_buffer_size(number);break;
		default:
			spinlock_unlock(&endpoint->lock);
			RET(ENOPROTOOPT);
	}
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static int udp_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	inet_flow flow;
	inet_route route;
	bool need_mtu=false;
	int number=0,r;
	if(unlikely(!endpoint||!value||!length))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(level==SOL_IP){
		if(sock->domain!=AF_INET){
			spinlock_unlock(&endpoint->lock);
			RET(ENOPROTOOPT);
		}
		switch(option){
			case IP_MULTICAST_IF:
			case IP_MULTICAST_TTL:
			case IP_MULTICAST_LOOP:
				spinlock_unlock(&endpoint->lock);
				return udp_multicast_getsockopt(
					sock,level,option,value,length
				);
			case IP_TTL:number=endpoint->hop_limit;break;
			case IP_TOS:number=endpoint->flow.tos;break;
			case IP_MTU_DISCOVER:number=endpoint->flow.pmtudisc;break;
			case IP_PKTINFO:number=endpoint->recv_pktinfo?1:0;break;
			case IP_RECVTTL:number=endpoint->recv_hop_limit?1:0;break;
			case IP_MTU:
				if(!endpoint->connected){
					spinlock_unlock(&endpoint->lock);
					RET(ENOTCONN);
				}
				flow=endpoint->flow;
				need_mtu=true;
				break;
			default:
				spinlock_unlock(&endpoint->lock);
				RET(ENOPROTOOPT);
		}
	}else if(level==SOL_IPV6){
		if(sock->domain!=AF_INET6){
			spinlock_unlock(&endpoint->lock);
			RET(ENOPROTOOPT);
		}
		switch(option){
			case IPV6_MULTICAST_IF:
			case IPV6_MULTICAST_HOPS:
			case IPV6_MULTICAST_LOOP:
				spinlock_unlock(&endpoint->lock);
				return udp_multicast_getsockopt(
					sock,level,option,value,length
				);
			case IPV6_UNICAST_HOPS:
				number=endpoint->hop_limit;
				break;
			case IPV6_TCLASS:
				number=endpoint->flow.traffic_class;
				break;
			case IPV6_MTU_DISCOVER:
				number=endpoint->flow.pmtudisc;
				break;
			case IPV6_RECVPKTINFO:
			case IPV6_2292PKTINFO:
				number=endpoint->recv_pktinfo?1:0;
				break;
			case IPV6_RECVHOPLIMIT:
				number=endpoint->recv_hop_limit?1:0;
				break;
			case IPV6_V6ONLY:number=endpoint->v6_only?1:0;break;
			case IPV6_MTU:
				if(!endpoint->connected){
					spinlock_unlock(&endpoint->lock);
					RET(ENOTCONN);
				}
				flow=endpoint->flow;
				need_mtu=true;
				break;
			default:
				spinlock_unlock(&endpoint->lock);
				RET(ENOPROTOOPT);
			}
	}else if(level==SOL_UDP){
		if(sock->domain!=AF_INET6||
			(option!=UDP_NO_CHECK6_TX&&option!=UDP_NO_CHECK6_RX)
		){
			spinlock_unlock(&endpoint->lock);
			RET(ENOPROTOOPT);
		}
		number=option==UDP_NO_CHECK6_TX?
			(endpoint->no_check6_tx?1:0):(endpoint->no_check6_rx?1:0);
	}else if(level==SOL_SOCKET){
		switch(option){
			case SO_BROADCAST:number=endpoint->broadcast?1:0;break;
			case SO_DONTROUTE:number=endpoint->dont_route?1:0;break;
			case SO_NO_CHECK:
				if(sock->domain!=AF_INET){
					spinlock_unlock(&endpoint->lock);
					RET(ENOPROTOOPT);
				}
				number=endpoint->no_check?1:0;
				break;
			case SO_REUSEADDR:number=endpoint->reuse_address?1:0;break;
			case SO_REUSEPORT:number=endpoint->reuse_port?1:0;break;
			case SO_RCVBUF:number=(int)MIN(
				endpoint->receive_limit,(size_t)INT_MAX
			);break;
			case SO_SNDBUF:number=(int)MIN(
				endpoint->send_limit,(size_t)INT_MAX
			);break;
			default:
				spinlock_unlock(&endpoint->lock);
				RET(ENOPROTOOPT);
		}
	}else{
		spinlock_unlock(&endpoint->lock);
		RET(ENOPROTOOPT);
	}
	spinlock_unlock(&endpoint->lock);
	if(need_mtu){
		if((r=inet_flow_route(&flow,&route,false))!=0)return r;
		number=(int)MIN(route.path_mtu,(size_t)INT_MAX);
	}
	return udp_option_write_int(value,length,number);
}

static int udp_shutdown(socket*sock,int how){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	int r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	CHKRET(mutex_lock(&endpoint->state_lock));
	spinlock_lock(&udp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(!endpoint->connected)r=ENOTCONN;
	else{
		if(how==SHUT_RD||how==SHUT_RDWR){
			endpoint->read_shutdown=true;
			wait_queue_wake(&endpoint->read_wait);
		}
		if(how==SHUT_WR||how==SHUT_RDWR)
			endpoint->write_shutdown=true;
	}
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&udp_table_lock);
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}

static const socket_operations udp_operations={
	.release=udp_release,
	.set_bound_ifindex=udp_set_bound_ifindex,
	.bind=udp_bind,
	.connect=udp_connect,
	.getname=udp_getname,
	.sendmsg=udp_sendmsg,
	.recvmsg=udp_recvmsg,
	.setsockopt=udp_setsockopt,
	.getsockopt=udp_getsockopt,
	.shutdown=udp_shutdown,
	.ioctl=inet_socket_ioctl,
	.poll=udp_poll,
};

int udp_socket_create(socket*sock,int protocol){
	udp_endpoint*endpoint;
	if(unlikely(!sock||sock->type!=SOCK_DGRAM||protocol!=IPPROTO_UDP))
		RET(EPROTONOSUPPORT);
	if(unlikely(!inet_network_get((sa_family_t)sock->domain)))
		return errno?:EAFNOSUPPORT;
	if(unlikely(!(endpoint=udp_endpoint_new(sock))))return errno?:ENOMEM;
	sock->private=endpoint;
	sock->protocol=IPPROTO_UDP;
	sock->ops=&udp_operations;
	return 0;
}

int udp_socket_snapshot(
	sa_family_t family,udp_socket_info*out,size_t capacity,
	size_t*written,size_t*total
){
	size_t used=0,count=0;
	if(unlikely(!written||!total||(capacity&&!out)))RET(EINVAL);
	if(unlikely(family!=AF_UNSPEC&&family!=AF_INET&&family!=AF_INET6))
		RET(EAFNOSUPPORT);
	spinlock_lock(&udp_table_lock);
	for(unsigned bucket=0;bucket<UDP_HASH_SIZE;bucket++){
		for(
			udp_endpoint*endpoint=udp_table[bucket];endpoint;
			endpoint=endpoint->hash_next
		){
			udp_socket_info info={0};
			spinlock_lock(&endpoint->lock);
			if(
				!endpoint->bound||endpoint->closed||
				(family!=AF_UNSPEC&&endpoint->bind_address.family!=family)
			){
				spinlock_unlock(&endpoint->lock);
				continue;
			}
			info.flow=endpoint->flow;
			if(!endpoint->connected)
				info.flow.local.address=endpoint->bind_address;
			if(info.flow.remote.address.family==AF_UNSPEC)
				info.flow.remote.address.family=
					endpoint->bind_address.family;
			inet_endpoint_present(
				endpoint->bind_address.family,&info.flow.local
			);
			inet_endpoint_present(
				endpoint->bind_address.family,&info.flow.remote
			);
			info.inode=endpoint->owner&&endpoint->owner->file?
				endpoint->owner->file->ino:0;
			info.pointer=(uintptr_t)endpoint;
			info.pid=endpoint->owner?endpoint->owner->creator_pid:0;
			info.uid=endpoint->owner?endpoint->owner->creator_uid:0;
			info.bucket=bucket;
			info.refcount=(unsigned)atomic_read(&endpoint->refs);
				info.drops=endpoint->drops;
			info.receive_queue=endpoint->queued_bytes;
			info.state=endpoint->connected?TCP_ESTABLISHED:TCP_CLOSE;
			spinlock_unlock(&endpoint->lock);
			if(used<capacity)out[used++]=info;
			count++;
		}
	}
	spinlock_unlock(&udp_table_lock);
	*written=used;
	*total=count;
	return 0;
}

static inet_transport_protocol udp_protocol={
	.type=SOCK_DGRAM,
	.protocol=IPPROTO_UDP,
	.default_protocol=true,
	.create=udp_socket_create,
	.receive=udp_receive,
	.error=udp_transport_error,
};

static void udp_init(void){
	(void)udp_multicast_notifier_register();
	(void)inet_transport_register(&udp_protocol);
}
KERNEL_CONSTRUCTOR(udp_init);

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * UDP socket message I/O and ancillary-data handling.
 */

#define TAG "udp-socket-io"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/udp.h>
#include<kernel/net/inet.h>
#include<kernel/net/socket.h>
#include<kernel/task/poll.h>
#include<kernel/task/signal.h>
#include<kernel/time/timer.h>
#include "udp-private.h"

static int udp_send_control_parse(
	const socket_message*message,sa_family_t family,udp_send_options*options
){
	struct cmsghdr header;
	size_t offset=0,next,payload,payload_offset;
	if(unlikely(!message||!options))RET(EINVAL);
	memzero(options,sizeof(*options));
	if(!message->control_length)return 0;
	if(unlikely(message->control_length>message->control.length))RET(EINVAL);
	while(offset<message->control_length){
		if(unlikely(message->control_length-offset<sizeof(header)))RET(EINVAL);
		if(unlikely(socket_buffer_read(
			&message->control,offset,&header,sizeof(header)
			)!=0))RET(EFAULT);
		if(unlikely(header.cmsg_len<CMSG_LEN(0)||header.cmsg_len>message->control_length-offset))RET(EINVAL);
		if(unlikely(header.cmsg_len>SIZE_MAX-(sizeof(size_t)-1)))RET(EINVAL);
		payload=header.cmsg_len-CMSG_ALIGN(sizeof(header));
		payload_offset=offset+CMSG_ALIGN(sizeof(header));
		if(header.cmsg_level==SOL_IP&&family==AF_INET){
			switch(header.cmsg_type){
				case IP_PKTINFO:{
					struct in_pktinfo info;
					if(unlikely(payload!=sizeof(info)))
						RET(EINVAL);
					if(unlikely(socket_buffer_read(
						&message->control,payload_offset,&info,sizeof(info)
					)!=0))RET(EFAULT);
					if(unlikely(info.ipi_ifindex<0))RET(EINVAL);
					options->source_set=false;
					options->ifindex=(uint32_t)info.ipi_ifindex;
					if(info.ipi_spec_dst.s_addr){
						inet_address_set_ipv4(
							&options->source,info.ipi_spec_dst.s_addr
						);
						options->source_set=true;
					}
					break;
				}
				case IP_TTL:{
					int value;
					if(unlikely(payload!=sizeof(value)))
						RET(EINVAL);
					if(unlikely(socket_buffer_read(
						&message->control,payload_offset,&value,sizeof(value)
					)!=0))RET(EFAULT);
					if(unlikely(value<1||value>255))RET(EINVAL);
					options->hop_limit=(uint8_t)value;
					options->hop_limit_set=true;
					break;
				}
				default:RET(EINVAL);
			}
		}else if(header.cmsg_level==SOL_IPV6&&family==AF_INET6){
			switch(header.cmsg_type){
				case IPV6_PKTINFO:{
					struct in6_pktinfo info;
					inet_address source;
					if(unlikely(payload!=sizeof(info)))
						RET(EINVAL);
					if(unlikely(socket_buffer_read(
						&message->control,payload_offset,&info,sizeof(info)
					)!=0))RET(EFAULT);
					options->ifindex=info.ipi6_ifindex;
					options->source_set=false;
					inet_address_set_ipv6(&source,info.ipi6_addr.s6_addr);
					if(!inet_address_is_any(&source)){
						options->source=source;
						options->source_set=true;
					}
					break;
				}
				case IPV6_HOPLIMIT:{
					int value;
					if(unlikely(payload!=sizeof(value)))
						RET(EINVAL);
					if(unlikely(socket_buffer_read(
						&message->control,payload_offset,&value,sizeof(value)
					)!=0))RET(EFAULT);
					if(unlikely(value<-1||value>255))RET(EINVAL);
					options->hop_limit_set=false;
					if(value>=0){
						options->hop_limit=(uint8_t)value;
						options->hop_limit_set=true;
					}
					break;
				}
				default:RET(EINVAL);
			}
		}else RET(EINVAL);
		if(unlikely(CMSG_ALIGN(header.cmsg_len)>SIZE_MAX-offset))RET(EINVAL);
		next=offset+CMSG_ALIGN(header.cmsg_len);
		/* Linux accepts an omitted or partially present final alignment pad. */
		if(next>message->control_length)next=message->control_length;
		if(unlikely(next<=offset))RET(EINVAL);
		offset=next;
	}
	return 0;
}

int udp_sendmsg(
	socket*sock,socket_message*message,size_t*sent
){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	udp_send_options options;
	inet_endpoint_address destination;
	inet_flow flow;
	inet_route route;
	struct udphdr*header;
	uint8_t*datagram;
	size_t total;
	uint32_t ifindex,socket_ifindex;
	uint16_t checksum;
	uint8_t hop_limit;
	uint32_t multicast_ifindex;
	bool broadcast,multicast,no_check,no_check6_tx,dont_route,multicast_loop_disable,named;
	int r=0;
	if(sent)*sent=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(
		MSG_DONTWAIT|MSG_DONTROUTE|MSG_NOSIGNAL|MSG_CONFIRM|
		MSG_EOR|MSG_BATCH
	)))RET(EOPNOTSUPP);
	if(unlikely(message->length>UDP_DATAGRAM_MAX-sizeof(*header)))
		RET(EMSGSIZE);
	CHKRET(udp_send_control_parse(
		message,(sa_family_t)sock->domain,&options
	));
	total=sizeof(*header)+message->length;
	datagram=zalloc(total);
	if(unlikely(!datagram))RET(ENOMEM);
	if(message->length&&unlikely(socket_message_read(
		message,0,datagram+sizeof(*header),message->length
	)!=0)){
		free(datagram);
		RET(EFAULT);
	}
	named=message->has_name;
	if(named){
		r=inet_address_parse(
			(sa_family_t)sock->domain,&message->name,false,&destination
		);
		if(r)goto done;
		if(!destination.port){
			r=EINVAL;
			goto done;
		}
	}
	if((r=mutex_lock(&endpoint->state_lock))!=0)goto done;
	socket_ifindex=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	if((r=udp_autobind(endpoint,socket_ifindex))!=0)goto unlock_state;
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(endpoint->write_shutdown)r=EPIPE;
	else if(!named&&!endpoint->connected)r=EDESTADDRREQ;
	else{
		flow=endpoint->flow;
		flow.local.address=endpoint->source_address;
		r=udp_ifindex_merge(
			socket_ifindex,endpoint->bind_ifindex,&ifindex
		);
		if(!r)r=udp_ifindex_merge(
			ifindex,options.ifindex,&flow.local.ifindex
		);
		if(r){
			spinlock_unlock(&endpoint->lock);
			goto unlock_state;
		}
		if(named){
			flow.remote=destination;
		}
		if(options.source_set){
			bool source_conflict=!inet_address_is_any(&endpoint->source_address)&&!inet_address_equal(&endpoint->source_address,&options.source);
			if(source_conflict)r=EINVAL;
			else flow.local.address=options.source;
		}
		if(!r)r=udp_flow_normalize_locked(endpoint,&flow);
		multicast=inet_address_is_multicast(&flow.remote.address);
		multicast_ifindex=endpoint->owner->domain==AF_INET?
			endpoint->multicast_ifindex_v4:endpoint->multicast_ifindex_v6;
		multicast_loop_disable=multicast&&!endpoint->multicast_loop;
		if(!r&&multicast&&!options.ifindex)
			r=udp_ifindex_merge(
				flow.local.ifindex,multicast_ifindex,&flow.local.ifindex
			);
		hop_limit=options.hop_limit_set?options.hop_limit:
			(multicast?endpoint->multicast_hop_limit:endpoint->hop_limit);
		broadcast=endpoint->broadcast;
		no_check=endpoint->no_check;
		no_check6_tx=endpoint->no_check6_tx;
		dont_route=endpoint->dont_route||
			has_bit(message->flags,MSG_DONTROUTE);
		if(total>endpoint->send_limit)r=EMSGSIZE;
	}
	spinlock_unlock(&endpoint->lock);
	if(r)goto unlock_state;
	if((r=inet_flow_route(&flow,&route,dont_route))!=0)goto unlock_state;
	if(inet_address_is_broadcast(
		&flow.remote.address,flow.local.ifindex
	)&&!broadcast){
		r=EACCES;
		goto unlock_state;
	}
	if(
		flow.remote.address.family==AF_INET&&
		total>UINT16_MAX-sizeof(struct iphdr)
	){
		r=EMSGSIZE;
		goto unlock_state;
	}
	if(flow.remote.address.family==AF_INET6&&total>route.transport_mtu){
		r=EMSGSIZE;
		goto unlock_state;
	}
	if(!named){
		spinlock_lock(&endpoint->lock);
		if(endpoint->connected&&inet_address_equal(
			&endpoint->flow.remote.address,&flow.remote.address
		)&&endpoint->flow.remote.port==flow.remote.port)
			endpoint->flow.local=flow.local;
		spinlock_unlock(&endpoint->lock);
	}
	header=(struct udphdr*)datagram;
	header->source=flow.local.port;
	header->dest=flow.remote.port;
	header->len=htons((uint16_t)total);
	if(!(
		(no_check&&flow.remote.address.family==AF_INET)||
		(no_check6_tx&&flow.remote.address.family==AF_INET6)
	)){
		if((r=inet_flow_checksum(
			&flow,IPPROTO_UDP,datagram,total,&checksum
		))!=0)goto unlock_state;
		header->check=checksum?:UINT16_MAX;
	}
	mutex_unlock(&endpoint->state_lock);
	r=inet_flow_output_loop(
		&flow,IPPROTO_UDP,datagram,total,hop_limit,
		has_bit(message->flags,MSG_DONTWAIT),broadcast,dont_route,
		!multicast_loop_disable
	);
	if(!r&&sent)*sent=message->length;
	goto done;
	unlock_state:
	mutex_unlock(&endpoint->state_lock);
	done:
	free(datagram);
	if(r==EPIPE&&!has_bit(message->flags,MSG_NOSIGNAL))
		signal_raise(SIGPIPE,SI_KERNEL,0);
	if(r)return SETERR(r);
	return 0;
}

static int udp_control_append(
	socket_message*message,int level,int type,const void*data,size_t length
){
	struct cmsghdr header;
	size_t offset,space,cmsg_length,emitted,payload_offset,available,copy;
	if(unlikely(!message||(!data&&length)))RET(EINVAL);
	offset=message->control_length;
	space=CMSG_SPACE(length);
	cmsg_length=CMSG_LEN(length);
	if(offset>message->control.length){
		message->result_flags|=MSG_CTRUNC;
		return 0;
	}
	available=message->control.length-offset;
	if(available<sizeof(header)){
		message->result_flags|=MSG_CTRUNC;
		return 0;
	}
	emitted=MIN(cmsg_length,available);
	header=(struct cmsghdr){
		.cmsg_len=emitted,
		.cmsg_level=level,
		.cmsg_type=type,
	};
	if(socket_buffer_write(
		&message->control,offset,&header,sizeof(header)
	)!=0)RET(EFAULT);
	payload_offset=offset+CMSG_ALIGN(sizeof(header));
	copy=emitted>payload_offset-offset?
		MIN(length,emitted-(payload_offset-offset)):0;
	if(copy&&socket_buffer_write(
		&message->control,payload_offset,data,copy
	)!=0)RET(EFAULT);
	if(available<cmsg_length){
		message->result_flags|=MSG_CTRUNC;
	}
	message->control_length+=MIN(space,available);
	return 0;
}

static int udp_recv_control(
	socket_message*message,const udp_packet*packet,
	sa_family_t presentation_family,bool recv_pktinfo,bool recv_hop_limit
){
	int r;
	if(
		recv_pktinfo&&presentation_family==AF_INET6&&
		packet->flow.local.address.family==AF_INET
	){
		struct in6_pktinfo info={.ipi6_ifindex=packet->flow.local.ifindex};
		info.ipi6_addr.s6_addr[10]=0xff;
		info.ipi6_addr.s6_addr[11]=0xff;
		memcpy(
			info.ipi6_addr.s6_addr+12,&packet->flow.local.address.addr.v4,
			sizeof(packet->flow.local.address.addr.v4)
		);
		r=udp_control_append(
			message,SOL_IPV6,IPV6_PKTINFO,&info,sizeof(info)
		);
		if(r)return r;
	}else if(recv_pktinfo&&packet->flow.local.address.family==AF_INET){
		struct in_pktinfo info={
			.ipi_ifindex=(int)packet->flow.local.ifindex,
			.ipi_spec_dst={.s_addr=packet->local_address.addr.v4},
			.ipi_addr={.s_addr=packet->flow.local.address.addr.v4},
		};
		r=udp_control_append(
			message,SOL_IP,IP_PKTINFO,&info,sizeof(info)
		);
		if(r)return r;
	}else if(recv_pktinfo&&packet->flow.local.address.family==AF_INET6){
		struct in6_pktinfo info={.ipi6_ifindex=packet->flow.local.ifindex};
		memcpy(
			info.ipi6_addr.s6_addr,packet->flow.local.address.addr.v6,
			sizeof(info.ipi6_addr.s6_addr)
		);
		r=udp_control_append(
			message,SOL_IPV6,IPV6_PKTINFO,&info,sizeof(info)
		);
		if(r)return r;
	}
	if(recv_hop_limit&&packet->flow.local.address.family==AF_INET6){
		int value=packet->hop_limit;
		r=udp_control_append(
			message,SOL_IPV6,IPV6_HOPLIMIT,
			&value,sizeof(value)
		);
		if(r)return r;
	}else if(recv_hop_limit&&presentation_family==AF_INET){
		int value=packet->hop_limit;
		r=udp_control_append(
			message,SOL_IP,IP_TTL,&value,sizeof(value)
		);
		if(r)return r;
	}
	return 0;
}

int udp_recvmsg(
	socket*sock,socket_message*message,size_t*received
){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	udp_packet*packet;
	list*node;
	size_t copy,reported,charge;
	bool peek,recv_pktinfo,recv_hop_limit,free_packet=false;
	uint64_t timeout,deadline=0;
	int r=0;
	if(received)*received=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(
		MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC|MSG_WAITALL|MSG_CMSG_CLOEXEC
	)))RET(EOPNOTSUPP);
	peek=has_bit(message->flags,MSG_PEEK);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	if((r=mutex_lock(&endpoint->receive_lock))!=0)return r;
	spinlock_lock(&endpoint->lock);
	while(!(node=endpoint->receive.head)){
		spinlock_lock(&sock->lock);
		if(sock->error){
			r=sock->error;
			sock->error=0;
			spinlock_unlock(&sock->lock);
			goto done;
		}
		spinlock_unlock(&sock->lock);
		if(endpoint->closed||endpoint->read_shutdown)goto done;
		if(has_bit(message->flags,MSG_DONTWAIT)){
			r=EAGAIN;
			goto done;
		}
		if(deadline){
			uint64_t now=timer_read_milliseconds();
			if(now>=deadline)r=ETIMEDOUT;
			else r=wait_queue_wait_guarded_timeout(
				&endpoint->read_wait,&endpoint->lock,deadline-now
			);
			if(r==ETIMEDOUT)r=EAGAIN;
		}else r=wait_queue_wait_guarded(
			&endpoint->read_wait,&endpoint->lock
		);
		if(r)goto done;
	}
	container_val(found,node,udp_packet,node);
	packet=found;
	copy=MIN(message->length,packet->length);
	if(copy<packet->length)message->result_flags|=MSG_TRUNC;
	recv_pktinfo=endpoint->recv_pktinfo;
	recv_hop_limit=endpoint->recv_hop_limit;
	spinlock_unlock(&endpoint->lock);
	if(copy&&socket_message_write(message,0,packet->data,copy)!=0){
		r=EFAULT;
		goto finish;
	}
	if(message->has_name){
		inet_endpoint_address peer=packet->flow.remote;
		inet_endpoint_present((sa_family_t)sock->domain,&peer);
		inet_address_store(&message->name,&peer);
	}
	if((r=udp_recv_control(
		message,packet,(sa_family_t)sock->domain,
		recv_pktinfo,recv_hop_limit
	))!=0){
		/* Linux keeps a successfully copied payload when ancillary copyout
		 * faults. The invalid control buffer contributes no output. */
		if(r==EFAULT){
			message->control_length=0;
			r=0;
		}else goto finish;
	}
	reported=has_bit(message->flags,MSG_TRUNC)?packet->length:copy;
	finish:
	if(!peek){
		charge=sizeof(*packet)+packet->length;
		spinlock_lock(&endpoint->lock);
		list_queue_remove(&endpoint->receive,&packet->node);
		endpoint->queued_bytes=endpoint->queued_bytes>=charge?
			endpoint->queued_bytes-charge:0;
		if(endpoint->queued_records)endpoint->queued_records--;
		spinlock_unlock(&endpoint->lock);
		free_packet=true;
	}
	if(!r&&received)*received=reported;
	mutex_unlock(&endpoint->receive_lock);
	if(free_packet)udp_packet_free(packet);
	if(r)return SETERR(r);
	return 0;
	done:
	spinlock_unlock(&endpoint->lock);
	mutex_unlock(&endpoint->receive_lock);
	if(r)return SETERR(r);
	return 0;
}

uint32_t udp_poll(socket*sock,poll_table*table){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t mask=0;
	bool error;
	if(unlikely(!endpoint))return POLLNVAL;
	poll_wait_key(
		sock->file,&endpoint->read_wait,table,
		POLLIN|POLLRDNORM|POLLERR|POLLHUP
	);
	spinlock_lock(&endpoint->lock);
	if(endpoint->receive.head||endpoint->read_shutdown)
		mask|=POLLIN|POLLRDNORM;
	if(endpoint->closed)mask|=POLLHUP;
	else if(!endpoint->write_shutdown)mask|=POLLOUT|POLLWRNORM;
	spinlock_lock(&sock->lock);
	error=sock->error!=0;
	spinlock_unlock(&sock->lock);
	if(error)mask|=POLLERR;
	spinlock_unlock(&endpoint->lock);
	return mask;
}

int udp_option_read_int(const socket_buffer*value,int*out){
	if(unlikely(!value||!out||value->length<sizeof(*out)))RET(EINVAL);
	return socket_buffer_read(value,0,out,sizeof(*out));
}

int udp_option_read_hop_limit(const socket_buffer*value,int*out){
	uint8_t byte;
	if(unlikely(!value||!out||!value->length))RET(EINVAL);
	if(value->length>=sizeof(*out))
		return socket_buffer_read(value,0,out,sizeof(*out));
	if(socket_buffer_read(value,0,&byte,sizeof(byte))!=0)RET(EFAULT);
	*out=byte;
	return 0;
}

int udp_option_write_int(
	socket_buffer*value,socklen_t*length,int number
){
	size_t copy;
	if(unlikely(!value||!length))RET(EINVAL);
	copy=MIN((size_t)*length,sizeof(number));
	if(copy&&socket_buffer_write(value,0,&number,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

size_t udp_buffer_size(int requested){
	size_t size;
	if(requested<0)return UDP_BUFFER_MAX;
	if(!requested)return UDP_BUFFER_MIN;
	size=(size_t)requested;
	if(size>UDP_BUFFER_MAX/2U)return UDP_BUFFER_MAX;
	size*=2U;
	return MAX((size_t)UDP_BUFFER_MIN,MIN(size,(size_t)UDP_BUFFER_MAX));
}

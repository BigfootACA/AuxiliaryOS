/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 raw-socket message I/O and socket options.
 */

#define TAG "ipv6-raw-io"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<linux/ipv6.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/socket.h>
#include<kernel/task/poll.h>
#include<kernel/time/timer.h>
#include "ipv6-private.h"

typedef struct ipv6_raw_send_options{
	struct in6_addr source;
	uint32_t ifindex;
	int hop_limit;
	bool source_set;
	bool ifindex_set;
	bool hop_limit_set;
}ipv6_raw_send_options;

static int ipv6_raw_send_control_parse(
	const socket_message*message,ipv6_raw_send_options*options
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
		if(unlikely(
			header.cmsg_level!=SOL_IPV6||header.cmsg_len<CMSG_LEN(0)||
			header.cmsg_len>message->control_length-offset
		))RET(EINVAL);
		payload=header.cmsg_len-CMSG_ALIGN(sizeof(header));
		payload_offset=offset+CMSG_ALIGN(sizeof(header));
		switch(header.cmsg_type){
			case IPV6_PKTINFO:{
				struct in6_pktinfo info;
				if(unlikely(payload!=sizeof(info)))RET(EINVAL);
				if(unlikely(socket_buffer_read(
					&message->control,payload_offset,&info,sizeof(info)
				)!=0))RET(EFAULT);
				options->source=info.ipi6_addr;
				options->source_set=!IN6_IS_ADDR_UNSPECIFIED(&info.ipi6_addr);
				options->ifindex=info.ipi6_ifindex;
				options->ifindex_set=info.ipi6_ifindex!=0;
				break;
			}
			case IPV6_HOPLIMIT:
				if(unlikely(payload!=sizeof(options->hop_limit)))RET(EINVAL);
				if(unlikely(socket_buffer_read(
					&message->control,payload_offset,&options->hop_limit,
					sizeof(options->hop_limit)
				)!=0))RET(EFAULT);
				if(unlikely(options->hop_limit<-1||options->hop_limit>255))RET(EINVAL);
				options->hop_limit_set=options->hop_limit>=0;
				break;
			default:RET(EINVAL);
		}
		if(unlikely(CMSG_ALIGN(header.cmsg_len)>SIZE_MAX-offset))RET(EINVAL);
		next=offset+CMSG_ALIGN(header.cmsg_len);
		if(next>message->control_length)next=message->control_length;
		if(unlikely(next<=offset))RET(EINVAL);
		offset=next;
	}
	return 0;
}

static int ipv6_raw_sendmsg(socket*sock,socket_message*message,size_t*sent){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	ipv6_raw_send_options options;
	struct sockaddr_in6 destination;
	inet_flow flow;
	uint8_t*payload;
	uint8_t hop_limit;
	uint32_t owner_ifindex,ifindex;
	inet_route route;
	int checksum_offset,protocol;
	bool connected,dont_route;
	int r;
	if(sent)*sent=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(MSG_DONTWAIT|MSG_DONTROUTE|MSG_NOSIGNAL)))RET(EOPNOTSUPP);
	if(unlikely(message->length>UINT16_MAX))RET(EMSGSIZE);
	CHKRET(ipv6_raw_send_control_parse(message,&options));
	memzero(&flow,sizeof(flow));
	spinlock_lock(&endpoint->lock);
	flow.local.address.family=AF_INET6;
	memcpy(flow.local.address.addr.v6,endpoint->local.s6_addr,16);
	flow.local.ifindex=endpoint->local_ifindex;
	connected=endpoint->connected;
	if(connected){
		flow.remote.address.family=AF_INET6;
		memcpy(flow.remote.address.addr.v6,endpoint->peer.s6_addr,16);
		flow.remote.ifindex=endpoint->peer_ifindex;
	}
	hop_limit=endpoint->hop_limit;
	checksum_offset=endpoint->checksum_offset;
	protocol=endpoint->protocol;
	if(options.source_set)
		memcpy(flow.local.address.addr.v6,options.source.s6_addr,sizeof(flow.local.address.addr.v6));
	if(options.ifindex_set)flow.local.ifindex=options.ifindex;
	if(options.hop_limit_set)hop_limit=(uint8_t)options.hop_limit;
	spinlock_unlock(&endpoint->lock);
	if(message->has_name){
		CHKRET(ipv6_raw_address_parse(&message->name,false,&destination));
		inet_address_set_ipv6(&flow.remote.address,destination.sin6_addr.s6_addr);
		flow.remote.ifindex=destination.sin6_scope_id;
	}else if(!connected)RET(EDESTADDRREQ);
	owner_ifindex=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	ifindex=flow.local.ifindex?:flow.remote.ifindex?:owner_ifindex;
	if(
		(flow.local.ifindex&&flow.local.ifindex!=ifindex)||
		(flow.remote.ifindex&&flow.remote.ifindex!=ifindex)||
		(owner_ifindex&&owner_ifindex!=ifindex)
	)RET(EINVAL);
	flow.local.ifindex=ifindex;
	dont_route=has_bit(message->flags,MSG_DONTROUTE);
	payload=message->length?malloc(message->length):NULL;
	if(unlikely(message->length&&!payload))RET(ENOMEM);
	if(socket_message_read(message,0,payload,message->length)!=0){
		free(payload);
		RET(EFAULT);
	}
	if(protocol==IPPROTO_ICMPV6)
		r=ipv6_icmp_output_flow(
			&flow,payload,message->length,hop_limit,
			has_bit(message->flags,MSG_DONTWAIT),has_bit(message->flags,MSG_DONTROUTE)
		);
	else{
		struct in6_addr source,destination;
		uint16_t checksum;
		/* Resolve an unspecified source before calculating the pseudo-header.
		 * ipv6_output_ex() performs the same selection internally, but the
		 * checksum must use that selected address as well. */
		if((r=inet_flow_route(&flow,&route,dont_route))!=0){
			free(payload);
			RET(r);
		}
		memcpy(source.s6_addr,flow.local.address.addr.v6,sizeof(source.s6_addr));
		memcpy(destination.s6_addr,flow.remote.address.addr.v6,sizeof(destination.s6_addr));
		if(checksum_offset>=0){
			if(message->length<2U||(size_t)checksum_offset>message->length-2U){
				free(payload);
				RET(EINVAL);
			}
			memzero(payload+checksum_offset,2);
			checksum=ipv6_checksum(
				&source,&destination,(uint8_t)protocol,payload,message->length
			);
			memcpy(payload+checksum_offset,&checksum,sizeof(checksum));
		}
		r=ipv6_output_ex(
			(uint8_t)protocol,&source,&destination,payload,message->length,
			hop_limit,flow.local.ifindex,has_bit(message->flags,MSG_DONTWAIT),
			dont_route
		);
	}
	free(payload);
	if(!r&&sent)*sent=message->length;
	return r;
}

static int ipv6_raw_control_append(socket_message*message,int type,const void*data,size_t length){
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
		.cmsg_level=SOL_IPV6,
		.cmsg_type=type,
	};
	if(socket_buffer_write(&message->control,offset,&header,sizeof(header))!=0)RET(EFAULT);
	payload_offset=offset+CMSG_ALIGN(sizeof(header));
	copy=emitted>payload_offset-offset?MIN(length,emitted-(payload_offset-offset)):0;
	if(copy&&socket_buffer_write(&message->control,payload_offset,data,copy)!=0)RET(EFAULT);
	if(available<cmsg_length)message->result_flags|=MSG_CTRUNC;
	message->control_length+=MIN(space,available);
	return 0;
}

static int ipv6_raw_recvmsg(socket*sock,socket_message*message,size_t*received){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	ipv6_raw_packet*packet;
	list*node;
	size_t copy,reported;
	uint64_t timeout,deadline=0;
	struct in6_addr destination;
	int hop_limit_cmsg,pktinfo_cmsg;
	bool peek;
	int r=0;
	if(received)*received=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(
		MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC|MSG_CMSG_CLOEXEC
	)))RET(EOPNOTSUPP);
	peek=has_bit(message->flags,MSG_PEEK);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	CHKRET(mutex_lock(&endpoint->receive_lock));
	spinlock_lock(&endpoint->lock);
	while(!(node=endpoint->receive.head)){
		if(endpoint->closed)goto done;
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
	container_val(found,node,ipv6_raw_packet,node);
	packet=found;
	copy=MIN(message->length,packet->length);
	destination=packet->destination;
	hop_limit_cmsg=endpoint->hop_limit_cmsg;
	pktinfo_cmsg=endpoint->pktinfo_cmsg;
	if(copy<packet->length)message->result_flags|=MSG_TRUNC;
	if(message->has_name)ipv6_raw_address_store(&message->name,&packet->source,packet->ifindex);
	spinlock_unlock(&endpoint->lock);
	if(copy&&socket_message_write(message,0,packet->data,copy)!=0){
		r=EFAULT;
		goto unlocked;
	}
	if(hop_limit_cmsg){
		int value=packet->hop_limit;
		r=ipv6_raw_control_append(message,hop_limit_cmsg,&value,sizeof(value));
		if(r)goto unlocked;
	}
	if(pktinfo_cmsg){
		struct in6_pktinfo info={
			.ipi6_addr=destination,
			.ipi6_ifindex=packet->ifindex,
		};
		r=ipv6_raw_control_append(
			message,pktinfo_cmsg,&info,sizeof(info)
		);
		if(r)goto unlocked;
	}
	reported=has_bit(message->flags,MSG_TRUNC)?packet->length:copy;
	if(!peek){
		spinlock_lock(&endpoint->lock);
		list_queue_remove(&endpoint->receive,&packet->node);
		if(endpoint->queued_bytes>=sizeof(*packet)+packet->length)
			endpoint->queued_bytes-=sizeof(*packet)+packet->length;
		else endpoint->queued_bytes=0;
		if(endpoint->queued_records)endpoint->queued_records--;
		spinlock_unlock(&endpoint->lock);
		ipv6_raw_packet_free(packet);
	}
	if(received)*received=reported;
	mutex_unlock(&endpoint->receive_lock);
	return 0;
	done:
	spinlock_unlock(&endpoint->lock);
	unlocked:
	mutex_unlock(&endpoint->receive_lock);
	if(r)return SETERR(r);
	return 0;
}

static uint32_t ipv6_raw_poll(socket*sock,poll_table*table){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t mask=0;
	if(unlikely(!endpoint))return POLLNVAL;
	poll_wait_key(sock->file,&endpoint->read_wait,table,POLLIN|POLLRDNORM|POLLERR|POLLHUP);
	spinlock_lock(&endpoint->lock);
	if(endpoint->receive.head)mask|=POLLIN|POLLRDNORM;
	if(endpoint->closed)mask|=POLLHUP;
	else mask|=POLLOUT|POLLWRNORM;
	spinlock_unlock(&endpoint->lock);
	return mask;
}

static int ipv6_raw_option_read_int(const socket_buffer*value,int*out){
	if(unlikely(!value||!out||value->length<sizeof(*out)))RET(EINVAL);
	return socket_buffer_read(value,0,out,sizeof(*out));
}

static int ipv6_raw_option_write_int(socket_buffer*value,socklen_t*length,int number){
	size_t copy;
	if(unlikely(!value||!length))RET(EINVAL);
	copy=MIN((size_t)*length,sizeof(number));
	if(copy&&socket_buffer_write(value,0,&number,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

static int ipv6_raw_setsockopt(socket*sock,int level,int option,const socket_buffer*value){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	int number,r;
	if(unlikely(!endpoint||!value))RET(EINVAL);
	if(level==IPPROTO_ICMPV6&&option==ICMP6_FILTER){
		struct icmp6_filter filter;
		if(value->length<sizeof(filter))RET(EINVAL);
		CHKRET(socket_buffer_read(value,0,&filter,sizeof(filter)));
		spinlock_lock(&endpoint->lock);
		endpoint->filter=filter;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(level==SOL_RAW&&option==IPV6_CHECKSUM){
		CHKRET(ipv6_raw_option_read_int(value,&number));
		if(number!=-1&&(number<0||number&1))RET(EINVAL);
		spinlock_lock(&endpoint->lock);
		endpoint->checksum_offset=number;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(level!=SOL_IPV6)RET(ENOPROTOOPT);
	if((r=ipv6_raw_option_read_int(value,&number))!=0)return r;
	if(option==IPV6_RECVHOPLIMIT||option==IPV6_2292HOPLIMIT){
		spinlock_lock(&endpoint->lock);
		endpoint->hop_limit_cmsg=number?(option==IPV6_2292HOPLIMIT?IPV6_2292HOPLIMIT:IPV6_HOPLIMIT):0;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(option==IPV6_RECVPKTINFO||option==IPV6_2292PKTINFO){
		spinlock_lock(&endpoint->lock);
		endpoint->pktinfo_cmsg=number?IPV6_PKTINFO:0;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(option==IPV6_UNICAST_HOPS){
		if(number==-1)number=64;
		else if(number<0||number>255)RET(EINVAL);
		spinlock_lock(&endpoint->lock);
		endpoint->hop_limit=(uint8_t)number;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(option==IPV6_V6ONLY){
		if(number)return 0;
		return SETERR(EINVAL);
	}
	RET(ENOPROTOOPT);
}

static int ipv6_raw_getsockopt(socket*sock,int level,int option,socket_buffer*value,socklen_t*length){
	ipv6_raw_endpoint*endpoint=sock?sock->private:NULL;
	inet_flow flow;
	inet_route route;
	int number,r=0;
	bool need_mtu=false;
	if(unlikely(!endpoint||!value||!length))RET(EINVAL);
	if(level==IPPROTO_ICMPV6&&option==ICMP6_FILTER){
		struct icmp6_filter filter;
		size_t copy=MIN((size_t)*length,sizeof(filter));
		spinlock_lock(&endpoint->lock);
		filter=endpoint->filter;
		spinlock_unlock(&endpoint->lock);
		if(copy&&socket_buffer_write(value,0,&filter,copy)!=0)RET(EFAULT);
		*length=(socklen_t)copy;
		return 0;
	}
	if(level==SOL_RAW&&option==IPV6_CHECKSUM){
		spinlock_lock(&endpoint->lock);
		number=endpoint->checksum_offset;
		spinlock_unlock(&endpoint->lock);
		return ipv6_raw_option_write_int(value,length,number);
	}
	if(level!=SOL_IPV6)RET(ENOPROTOOPT);
	spinlock_lock(&endpoint->lock);
	if(option==IPV6_RECVHOPLIMIT||option==IPV6_2292HOPLIMIT)number=endpoint->hop_limit_cmsg?1:0;
	else if(option==IPV6_RECVPKTINFO||option==IPV6_2292PKTINFO)
		number=endpoint->pktinfo_cmsg?1:0;
	else if(option==IPV6_UNICAST_HOPS)number=endpoint->hop_limit;
	else if(option==IPV6_CHECKSUM)number=endpoint->checksum_offset;
	else if(option==IPV6_V6ONLY)number=1;
	else if(option==IPV6_MTU&&endpoint->connected){
		memzero(&flow,sizeof(flow));
		inet_address_set_ipv6(&flow.local.address,endpoint->local.s6_addr);
		inet_address_set_ipv6(&flow.remote.address,endpoint->peer.s6_addr);
		flow.local.ifindex=endpoint->local_ifindex?:endpoint->peer_ifindex;
		need_mtu=true;
	}else r=option==IPV6_MTU?ENOTCONN:ENOPROTOOPT;
	spinlock_unlock(&endpoint->lock);
	if(r)return SETERR(r);
	if(need_mtu){
		CHKRET(inet_flow_route(&flow,&route,false));
		number=(int)MIN(route.path_mtu,(size_t)INT_MAX);
	}
	return ipv6_raw_option_write_int(value,length,number);
}

const socket_operations ipv6_raw_operations={
	.release=ipv6_raw_release,
	.set_bound_ifindex=ipv6_raw_set_bound_ifindex,
	.bind=ipv6_raw_bind,
	.connect=ipv6_raw_connect,
	.getname=ipv6_raw_getname,
	.sendmsg=ipv6_raw_sendmsg,
	.recvmsg=ipv6_raw_recvmsg,
	.setsockopt=ipv6_raw_setsockopt,
	.getsockopt=ipv6_raw_getsockopt,
	.ioctl=ipv6_ioctl,
	.poll=ipv6_raw_poll,
};

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv4 raw socket operations and family registration.
 */

#define TAG "ipv4-socket"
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
#include<netinet/ip.h>
#include<netinet/ip_icmp.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/socket.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task.h>
#include<kernel/task/poll.h>
#include<kernel/time/timer.h>
#include "ipv4-private.h"

int ipv4_raw_address_parse(const socket_address*address,bool allow_unspec,struct sockaddr_in*out){
	sa_family_t family;
	if(unlikely(!address||!out||address->length<sizeof(family)))RET(EINVAL);
	memcpy(&family,address->data,sizeof(family));
	if(allow_unspec&&family==AF_UNSPEC){
		memzero(out,sizeof(*out));
		return 1;
	}
	if(unlikely(family!=AF_INET))RET(EAFNOSUPPORT);
	if(unlikely(address->length<sizeof(*out)))RET(EINVAL);
	memcpy(out,address->data,sizeof(*out));
	if(unlikely(out->sin_port!=0))RET(EINVAL);
	return 0;
}

void ipv4_raw_address_store(socket_address*address,uint32_t value){
	struct sockaddr_in in;
	memzero(&in,sizeof(in));
	in.sin_family=AF_INET;
	in.sin_addr.s_addr=value;
	memzero(address,sizeof(*address));
	address->length=sizeof(in);
	memcpy(address->data,&in,sizeof(in));
}

typedef struct inet_send_options{
	struct in_addr source;
	uint32_t ifindex;
	int ttl;
	bool source_set;
	bool ifindex_set;
	bool ttl_set;
}inet_send_options;

static int inet_send_control_parse(
	const socket_message*message,inet_send_options*options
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
			header.cmsg_level!=SOL_IP||header.cmsg_len<CMSG_LEN(0)||
			header.cmsg_len>message->control_length-offset
		))RET(EINVAL);
		payload=header.cmsg_len-CMSG_ALIGN(sizeof(header));
		payload_offset=offset+CMSG_ALIGN(sizeof(header));
		switch(header.cmsg_type){
			case IP_PKTINFO:{
				struct in_pktinfo info;
				if(unlikely(payload!=sizeof(info)))RET(EINVAL);
				if(unlikely(socket_buffer_read(
					&message->control,payload_offset,&info,sizeof(info)
				)!=0))RET(EFAULT);
				if(unlikely(info.ipi_ifindex<0))RET(EINVAL);
				options->ifindex=(uint32_t)info.ipi_ifindex;
				options->ifindex_set=info.ipi_ifindex!=0;
				if(info.ipi_spec_dst.s_addr){
					options->source=info.ipi_spec_dst;
					options->source_set=true;
				}
				break;
			}
			case IP_TTL:
				if(unlikely(payload!=sizeof(options->ttl)))RET(EINVAL);
				if(unlikely(socket_buffer_read(
					&message->control,payload_offset,&options->ttl,
					sizeof(options->ttl)
				)!=0))RET(EFAULT);
				if(unlikely(options->ttl<1||options->ttl>255))RET(EINVAL);
				options->ttl_set=true;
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

static int inet_control_append(
	socket_message*message,int type,const void*data,size_t length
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
		.cmsg_level=SOL_IP,
		.cmsg_type=type,
	};
	if(socket_buffer_write(&message->control,offset,&header,sizeof(header))!=0)
		RET(EFAULT);
	payload_offset=offset+CMSG_ALIGN(sizeof(header));
	copy=emitted>payload_offset-offset?
		MIN(length,emitted-(payload_offset-offset)):0;
	if(copy&&socket_buffer_write(
		&message->control,payload_offset,data,copy
	)!=0)RET(EFAULT);
	if(available<cmsg_length)message->result_flags|=MSG_CTRUNC;
	message->control_length+=MIN(space,available);
	return 0;
}

int inet_release(socket*sock){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	list_queue packets=list_queue_initiator;
	list*node;
	if(!endpoint)return 0;
	sock->private=NULL;
	/* Serialize queue teardown with inet_recvmsg's packet access. */
	(void)mutex_lock_uninterruptible(&endpoint->receive_lock);
	inet_endpoint_remove(endpoint);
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
		container_val(packet,node,inet_packet,node);
		inet_packet_free(packet);
	}
	mutex_unlock(&endpoint->receive_lock);
	inet_endpoint_put(endpoint);
	return 0;
}

int inet_bind(socket*sock,const socket_address*address){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_in in;
	int r;
	if(unlikely(!endpoint))RET(EINVAL);
	if((r=ipv4_raw_address_parse(address,false,&in))!=0)return r;
	if(in.sin_addr.s_addr&&!ipv4_address_is_local(in.sin_addr.s_addr))RET(EADDRNOTAVAIL);
	spinlock_lock(&endpoint->lock);
	endpoint->local=in.sin_addr.s_addr;
	spinlock_unlock(&endpoint->lock);
	return 0;
}

int inet_connect(socket*sock,const socket_address*address,int flags){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_in in;
	int r;
	(void)flags;
	if(unlikely(!endpoint))RET(EINVAL);
	r=ipv4_raw_address_parse(address,true,&in);
	if(r!=0&&r!=1)return r;
	spinlock_lock(&endpoint->lock);
	if(r==1||!in.sin_addr.s_addr){
		endpoint->peer=0;
		endpoint->connected=false;
		spinlock_unlock(&endpoint->lock);
		spinlock_lock(&sock->lock);
		sock->state=SOCKET_UNCONNECTED;
		spinlock_unlock(&sock->lock);
		return 0;
	}
	endpoint->peer=in.sin_addr.s_addr;
	endpoint->connected=true;
	spinlock_unlock(&endpoint->lock);
	return 0;
}

int inet_getname(socket*sock,socket_address*address,bool peer){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t value;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(peer&&!endpoint->connected){
		spinlock_unlock(&endpoint->lock);
		RET(ENOTCONN);
	}
	value=peer?endpoint->peer:endpoint->local;
	spinlock_unlock(&endpoint->lock);
	ipv4_raw_address_store(address,value);
	return 0;
}

static int inet_sendmsg(
	socket*sock,socket_message*message,size_t*sent
){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	inet_send_options options;
	struct sockaddr_in destination_address;
	uint8_t*payload=NULL;
	uint32_t destination,source,ifindex,owner_ifindex;
	uint8_t ttl;
	bool broadcast,dont_route;
	int r=0;
	if(sent)*sent=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(MSG_DONTWAIT|MSG_DONTROUTE|MSG_NOSIGNAL)))
		RET(EOPNOTSUPP);
	if(endpoint->protocol==0)RET(EOPNOTSUPP);
	CHKRET(inet_send_control_parse(message,&options));
	if(message->has_name){
		r=ipv4_raw_address_parse(
			&message->name,false,&destination_address
		);
		if(r)return r;
		destination=destination_address.sin_addr.s_addr;
	}else{
		spinlock_lock(&endpoint->lock);
		if(!endpoint->connected)r=EDESTADDRREQ;
		destination=endpoint->peer;
		spinlock_unlock(&endpoint->lock);
		if(r)return SETERR(r);
	}
	payload=message->length?malloc(message->length):NULL;
	if(unlikely(message->length&&!payload))RET(ENOMEM);
	if(unlikely(message->length&&socket_message_read(
		message,0,payload,message->length
	)!=0)){
		free(payload);
		RET(EFAULT);
	}
	spinlock_lock(&endpoint->lock);
	source=options.source_set?options.source.s_addr:endpoint->local;
	ttl=options.ttl_set?(uint8_t)options.ttl:endpoint->ttl;
	broadcast=endpoint->broadcast;
	dont_route=endpoint->dont_route;
	spinlock_unlock(&endpoint->lock);
	owner_ifindex=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	ifindex=options.ifindex_set?options.ifindex:owner_ifindex;
	if(owner_ifindex&&options.ifindex_set&&owner_ifindex!=options.ifindex){
		free(payload);
		RET(EINVAL);
	}
	r=ipv4_output_ex(
		(uint8_t)endpoint->protocol,source,destination,payload,message->length,
		ttl,ifindex,has_bit(message->flags,MSG_DONTWAIT),broadcast,
		dont_route||has_bit(message->flags,MSG_DONTROUTE)
	);
	free(payload);
	if(!r&&sent)*sent=message->length;
	return r;
}

static int inet_recvmsg(
	socket*sock,socket_message*message,size_t*received
){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	inet_packet*packet;
	list*node;
	size_t copy,reported;
	uint64_t timeout,deadline=0;
	uint32_t local,ifindex;
	uint8_t tos,ttl;
	bool recv_pktinfo,recv_ttl,recv_tos;
	int r=0;
	bool peek;
	if(received)*received=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(
		MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC|MSG_CMSG_CLOEXEC
	)))
		RET(EOPNOTSUPP);
	peek=has_bit(message->flags,MSG_PEEK);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	if(unlikely((r=mutex_lock(&endpoint->receive_lock))!=0))return r;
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
	container_val(found,node,inet_packet,node);
	packet=found;
	copy=MIN(message->length,packet->length);
	local=packet->local;
	ifindex=packet->ifindex;
	tos=packet->tos;
	ttl=packet->ttl;
	recv_pktinfo=endpoint->recv_pktinfo;
	recv_ttl=endpoint->recv_ttl;
	recv_tos=endpoint->recv_tos;
	if(copy<packet->length)message->result_flags|=MSG_TRUNC;
	if(message->has_name)ipv4_raw_address_store(&message->name,packet->source);
	spinlock_unlock(&endpoint->lock);
	if(copy&&unlikely(socket_message_write(message,0,packet->data,copy)!=0)){
		r=EFAULT;
		goto unlocked;
	}
	if(recv_pktinfo){
		struct in_pktinfo info={
			.ipi_ifindex=(int)ifindex,
			.ipi_spec_dst={.s_addr=local},
			.ipi_addr={.s_addr=local},
		};
		r=inet_control_append(message,IP_PKTINFO,&info,sizeof(info));
		if(r)goto unlocked;
	}
	if(recv_ttl){
		int value=ttl;
		r=inet_control_append(message,IP_TTL,&value,sizeof(value));
		if(r)goto unlocked;
	}
	if(recv_tos){
		int value=tos;
		r=inet_control_append(message,IP_TOS,&value,sizeof(value));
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
		inet_packet_free(packet);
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

static uint32_t inet_poll(socket*sock,poll_table*table){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t mask=0;
	if(unlikely(!endpoint))return POLLNVAL;
	poll_wait_key(
		sock->file,&endpoint->read_wait,table,
		POLLIN|POLLRDNORM|POLLERR|POLLHUP
	);
	spinlock_lock(&endpoint->lock);
	if(endpoint->receive.head)mask|=POLLIN|POLLRDNORM;
	if(endpoint->closed)mask|=POLLHUP;
	else mask|=POLLOUT|POLLWRNORM;
	spinlock_unlock(&endpoint->lock);
	return mask;
}

static int inet_option_read_int(const socket_buffer*value,int*out){
	if(unlikely(!value||!out||value->length<sizeof(*out)))RET(EINVAL);
	return socket_buffer_read(value,0,out,sizeof(*out));
}

static int inet_option_read_ttl(const socket_buffer*value,int*out){
	uint8_t byte;
	if(unlikely(!value||!out||!value->length))RET(EINVAL);
	if(value->length>=sizeof(*out))
		return socket_buffer_read(value,0,out,sizeof(*out));
	if(socket_buffer_read(value,0,&byte,sizeof(byte))!=0)RET(EFAULT);
	*out=byte;
	return 0;
}

static int inet_option_write_int(
	socket_buffer*value,socklen_t*length,int result
){
	size_t copy;
	if(unlikely(!value||!length))RET(EINVAL);
	copy=MIN((size_t)*length,sizeof(result));
	if(copy&&socket_buffer_write(value,0,&result,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

static int inet_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	int number,r;
	if(unlikely(!endpoint||!value))RET(EINVAL);
	if(level==SOL_IP){
		if(option==IP_TTL){
			if((r=inet_option_read_ttl(value,&number))!=0)return r;
			if(number==-1)number=IPDEFTTL;
			else if(unlikely(number<1||number>255))RET(EINVAL);
			spinlock_lock(&endpoint->lock);
			endpoint->ttl=(uint8_t)number;
			spinlock_unlock(&endpoint->lock);
			return 0;
		}
		if(option==IP_PKTINFO||option==IP_RECVTTL||option==IP_RECVTOS){
			if((r=inet_option_read_int(value,&number))!=0)return r;
			spinlock_lock(&endpoint->lock);
			if(option==IP_PKTINFO)endpoint->recv_pktinfo=number!=0;
			else if(option==IP_RECVTTL)endpoint->recv_ttl=number!=0;
			else endpoint->recv_tos=number!=0;
			spinlock_unlock(&endpoint->lock);
			return 0;
		}
		RET(ENOPROTOOPT);
	}
	if(level!=SOL_SOCKET)RET(ENOPROTOOPT);
	switch(option){
		case SO_BROADCAST:
			if((r=inet_option_read_int(value,&number))!=0)return r;
			spinlock_lock(&endpoint->lock);
			endpoint->broadcast=number!=0;
			spinlock_unlock(&endpoint->lock);
			return 0;
		case SO_DONTROUTE:
			if((r=inet_option_read_int(value,&number))!=0)return r;
			spinlock_lock(&endpoint->lock);
			endpoint->dont_route=number!=0;
			spinlock_unlock(&endpoint->lock);
			return 0;
		default:RET(ENOPROTOOPT);
	}
}

static int inet_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	int number;
	if(unlikely(!endpoint||!value||!length))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(level==SOL_IP&&option==IP_TTL)
		number=endpoint->ttl?:IPDEFTTL;
	else if(level==SOL_IP&&option==IP_PKTINFO)
		number=endpoint->recv_pktinfo?1:0;
	else if(level==SOL_IP&&option==IP_RECVTTL)
		number=endpoint->recv_ttl?1:0;
	else if(level==SOL_IP&&option==IP_RECVTOS)
		number=endpoint->recv_tos?1:0;
	else if(level==SOL_SOCKET&&option==SO_BROADCAST)number=endpoint->broadcast?1:0;
	else if(level==SOL_SOCKET&&option==SO_DONTROUTE)number=endpoint->dont_route?1:0;
	else{
		spinlock_unlock(&endpoint->lock);
		RET(ENOPROTOOPT);
	}
	spinlock_unlock(&endpoint->lock);
	return inet_option_write_int(value,length,number);
}

static const socket_operations inet_operations={
	.release=inet_release,
	.bind=inet_bind,
	.connect=inet_connect,
	.getname=inet_getname,
	.sendmsg=inet_sendmsg,
	.recvmsg=inet_recvmsg,
	.setsockopt=inet_setsockopt,
	.getsockopt=inet_getsockopt,
	.ioctl=ipv4_ioctl,
	.poll=inet_poll,
};

static int inet_create(socket*sock,int protocol){
	inet_endpoint*endpoint;
	bool transport;
	if(unlikely(!sock))RET(EINVAL);
	transport=sock->type==SOCK_STREAM||(sock->type==SOCK_DGRAM&&protocol!=IPPROTO_ICMP);
	if(transport)return inet_transport_socket_create(sock,protocol);
	if(sock->type==SOCK_RAW||(sock->type==SOCK_DGRAM&&protocol==IPPROTO_ICMP)){
		/* usersns: namespace-local; raw sockets belong to the net namespace. */
		if(task_current()&&task_current()->mm&&
			!task_capable(task_current(),NS_CAP_NET_RAW))RET(EPERM);
	}
	if(sock->type==SOCK_DGRAM){
		if(protocol!=IPPROTO_ICMP)RET(EPROTONOSUPPORT);
	}else if(sock->type==SOCK_RAW){
		/* Raw IPv4 sockets may select any assigned IP protocol. */
		if(protocol<=IPPROTO_IP)RET(EPROTONOSUPPORT);
	}else RET(ESOCKTNOSUPPORT);
	endpoint=inet_endpoint_new(sock->type,protocol);
	if(unlikely(!endpoint))return errno?:ENOMEM;
	sock->private=endpoint;
	endpoint->owner=sock;
	sock->ops=&inet_operations;
	return 0;
}

static socket_family inet_family={
	.family=AF_INET,
	.create=inet_create,
};
REGISTER_SOCKET_FAMILY(inet_family);

static void ipv4_packet_init(void){
	int r=ipv4_backend_register();
	if(r&&r!=EEXIST)
		log_warn("register IPv4 INET backend failed: %s",strerror(r));
	r=ipv4_cleanup_register();
	if(r&&r!=EEXIST)
		log_warn("register IPv4 netdevice notifier failed: %s",strerror(r));
	r=ipv4_input_register();
	if(r&&r!=EEXIST)log_warn("register IPv4 packet handler failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(ipv4_packet_init);

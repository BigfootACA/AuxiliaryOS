/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * AF_PACKET socket data path.
 */

#define TAG "packet-socket"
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
#include<net/if.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/task/poll.h>
#include<kernel/time/timer.h>
#include "packet.h"

static int packet_address_read(const socket_address*address,struct sockaddr_ll*out){
	if(!address||!out||address->length<sizeof(*out))RET(EINVAL);
	memcpy(out,address->data,sizeof(*out));
	if(out->sll_family!=AF_PACKET)RET(EINVAL);
	if(out->sll_ifindex<0||out->sll_halen>sizeof(out->sll_addr))RET(EINVAL);
	return 0;
}

static void packet_address_store(socket_address*address,const struct sockaddr_ll*value){
	memzero(address,sizeof(*address));
	address->length=sizeof(*value);
	memcpy(address->data,value,sizeof(*value));
}

int packet_release(socket*sock){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	packet_membership*memberships,*membership;
	net_device*bound_dev;
	if(!endpoint)return 0;
	sock->private=NULL;
	/* Serialize ring teardown with packet_recvmsg's buffer access. */
	(void)mutex_lock_uninterruptible(&endpoint->receive_lock);
	spinlock_lock(&endpoint->lock);
	endpoint->closed=true;
	endpoint->owner=NULL;
	endpoint->receive_head=0;
	endpoint->receive_tail=0;
	endpoint->receive_used=0;
	memberships=endpoint->memberships;
	endpoint->memberships=NULL;
	bound_dev=endpoint->bound_dev;
	endpoint->bound_dev=NULL;
	endpoint->ifindex=0;
	wait_queue_wake(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	mutex_unlock(&endpoint->receive_lock);
	packet_endpoint_remove(endpoint);
	while((membership=memberships)){
		uint32_t flag=packet_membership_flag(membership->request.mr_type);
		memberships=membership->next;
		if(flag)(void)netdev_change_rx_mode(membership->dev,flag,-1);
		netdev_put(membership->dev);
		free(membership);
	}
	if(bound_dev)netdev_put(bound_dev);
	packet_endpoint_put(endpoint);
	return 0;
}

int packet_bind(socket*sock,const socket_address*address){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_ll ll;
	net_device*dev=NULL,*new_dev,*old=NULL;
	uint16_t protocol;
	uintn_t flags;
	int r;
	if(!endpoint)RET(EINVAL);
	CHKRET(packet_address_read(address,&ll));
	protocol=ntohs(ll.sll_protocol);
	if(ll.sll_ifindex){
		dev=netdev_get_by_index((uint32_t)ll.sll_ifindex);
		if(!dev)return errno?:ENODEV;
	}
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(dev){
		new_dev=dev;
		flags=spinlock_lock_irqsave(&new_dev->lock);
		if(!new_dev->registered)r=ENODEV;
		else{
			old=endpoint->bound_dev;
			endpoint->bound_dev=new_dev;
			dev=NULL;
			endpoint->ifindex=(uint32_t)ll.sll_ifindex;
			if(protocol)endpoint->protocol=protocol;
			r=0;
		}
		spinlock_unlock_irqrestore(&new_dev->lock,flags);
	}else{
		old=endpoint->bound_dev;
		endpoint->bound_dev=NULL;
		endpoint->ifindex=0;
		if(protocol)endpoint->protocol=protocol;
		r=0;
	}
	spinlock_unlock(&endpoint->lock);
	if(old)netdev_put(old);
	if(dev)netdev_put(dev);
	if(r)return SETERR(r);
	return 0;
}

int packet_getname(socket*sock,socket_address*address,bool peer){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_ll ll={
		.sll_family=AF_PACKET,
	};
	net_device*dev=NULL;
	net_device_info info;
	if(!endpoint||!address)RET(EINVAL);
	if(peer)RET(EOPNOTSUPP);
	spinlock_lock(&endpoint->lock);
	ll.sll_protocol=htons(endpoint->protocol);
	ll.sll_ifindex=(int)endpoint->ifindex;
	dev=netdev_get(endpoint->bound_dev);
	spinlock_unlock(&endpoint->lock);
	if(dev){
		if(netdev_get_info(dev,&info)==0){
			ll.sll_hatype=info.type;
			ll.sll_halen=(unsigned char)MIN(info.addr_len,sizeof(ll.sll_addr));
			memcpy(ll.sll_addr,info.dev_addr,ll.sll_halen);
		}
		netdev_put(dev);
	}
	packet_address_store(address,&ll);
	/* Linux exposes the complete sockaddr_ll object from getsockname(). */
	address->length=sizeof(ll);
	return 0;
}

static int packet_send_raw(net_device*dev,uint16_t protocol,const uint8_t*frame,size_t length,void*origin){
	const ethernet_header*header=(const ethernet_header*)frame;
	net_device_info device_info;
	net_packet_info packet_info;
	int r;
	CHKRET(netdev_get_info(dev,&device_info));
	if(device_info.type!=ARPHRD_ETHER)RET(EAFNOSUPPORT);
	if(length<ETH_HLEN)RET(EINVAL);
	if(length>device_info.mtu+ETH_HLEN)RET(EMSGSIZE);
	if(!protocol)protocol=ntohs(header->protocol);
	if(!protocol)RET(EINVAL);
	if((r=netdev_xmit(dev,frame,length))!=0)return r;
	packet_info=(net_packet_info){
		.link_header=frame,
		.link_header_length=ETH_HLEN,
		.source_address=header->source,
		.source_address_length=ETH_ALEN,
		.packet_type=PACKET_OUTGOING,
		.outgoing=true,
		.origin=origin,
	};
	(void)netdev_packet_outgoing(dev,protocol,frame+ETH_HLEN,length-ETH_HLEN,&packet_info);
	return 0;
}

int packet_sendmsg(socket*sock,socket_message*message,size_t*sent){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_ll ll={
		.sll_family=AF_PACKET,
	};
	net_device_info info;
	net_device*dev=NULL;
	uint8_t*payload=NULL;
	uint16_t protocol;
	uint32_t ifindex,bound;
	uint8_t type;
	int r;
	if(sent)*sent=0;
	if(!endpoint||!message)RET(EINVAL);
	if(message->flags&~(MSG_DONTWAIT|MSG_DONTROUTE|MSG_NOSIGNAL))RET(EOPNOTSUPP);
	if(!message->length)RET(EINVAL);
	if(message->has_name)CHKRET(packet_address_read(&message->name,&ll));
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		RET(EBADF);
	}
	if(message->has_name){
		ifindex=(uint32_t)ll.sll_ifindex;
		protocol=ntohs(ll.sll_protocol);
	}else{
		ifindex=endpoint->ifindex;
		protocol=endpoint->protocol;
		dev=netdev_get(endpoint->bound_dev);
	}
	type=endpoint->type;
	spinlock_unlock(&endpoint->lock);
	bound=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	if(bound&&ifindex&&bound!=ifindex){
		r=ENODEV;
		goto done;
	}
	if(!message->has_name&&!ifindex)ifindex=bound;
	if(ifindex==UINT32_MAX){
		r=ENODEV;
		goto done;
	}
	if(!ifindex){
		r=ENXIO;
		goto done;
	}
	if(!dev){
		dev=netdev_get_by_index(ifindex);
		if(!dev){
			r=errno?:ENXIO;
			goto done;
		}
	}
	if(netdev_get_info(dev,&info)!=0){
		r=errno?:ENODEV;
		goto done;
	}
	if(type==SOCK_DGRAM&&message->has_name){
		bool invalid;
		invalid=info.addr_len>sizeof(ll.sll_addr);
		invalid=invalid||ll.sll_halen!=info.addr_len;
		invalid=invalid||message->name.length<offsetof(struct sockaddr_ll,sll_addr)+ll.sll_halen;
		invalid=invalid||message->name.length<offsetof(struct sockaddr_ll,sll_addr)+info.addr_len;
		if(invalid){
			r=EINVAL;
			goto done;
		}
	}
	if(message->length>info.mtu+(type==SOCK_RAW?ETH_HLEN:0)){
		r=EMSGSIZE;
		goto done;
	}
	payload=malloc(message->length);
	if(!payload){
		r=ENOMEM;
		goto done;
	}
	if(socket_message_read(message,0,payload,message->length)!=0){
		r=EFAULT;
		goto free_payload;
	}
	if(type==SOCK_RAW)r=packet_send_raw(dev,protocol,payload,message->length,endpoint);
	else if(info.type==ARPHRD_LOOPBACK)r=netdev_xmit_protocol(dev,protocol,payload,message->length);
	else if(info.type!=ARPHRD_ETHER)r=EAFNOSUPPORT;
	else{
		static const uint8_t zero[ETH_ALEN]={0};
		const uint8_t*destination;
		destination=message->has_name?ll.sll_addr:(has_bit(info.flags,NETDEV_F_NOARP)?zero:NULL);
		if(!destination)r=EINVAL;
		else r=ethernet_xmit_from(dev,destination,protocol,payload,message->length,endpoint);
	}
	free_payload:
	free(payload);
	done:
	if(dev)netdev_put(dev);
	if(!r&&sent)*sent=message->length;
	if(r)return SETERR(r);
	return 0;
}

static int packet_auxdata(socket_message*message,const packet_record*record){
	struct cmsghdr header={
		.cmsg_len=CMSG_LEN(sizeof(struct tpacket_auxdata)),
		.cmsg_level=SOL_PACKET,
		.cmsg_type=PACKET_AUXDATA,
	};
	struct tpacket_auxdata aux={
		.tp_status=TP_STATUS_USER|
			(record->checksum_state==NETDEV_CHECKSUM_VALIDATED?
				TP_STATUS_CSUM_VALID:
			 record->checksum_state==NETDEV_CHECKSUM_PARTIAL?
				TP_STATUS_CSUMNOTREADY:0),
		.tp_len=record->length,
		.tp_snaplen=record->length,
		.tp_mac=0,
		.tp_net=record->network_offset,
	};
	size_t space=CMSG_SPACE(sizeof(aux));
	if(message->control.length<space){
		message->result_flags|=MSG_CTRUNC;
		message->control_length=0;
		return 0;
	}
	if(socket_buffer_write(&message->control,0,&header,sizeof(header))!=0)RET(EFAULT);
	if(socket_buffer_write(&message->control,CMSG_ALIGN(sizeof(header)),&aux,sizeof(aux))!=0)RET(EFAULT);
	if(space>header.cmsg_len){
		static const uint8_t zero[sizeof(size_t)]={0};
		if(socket_buffer_write(&message->control,header.cmsg_len,zero,space-header.cmsg_len)!=0)RET(EFAULT);
	}
	message->control_length=space;
	return 0;
}

int packet_recvmsg(socket*sock,socket_message*message,size_t*received){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	packet_record record,current;
	uint8_t*data=NULL;
	size_t copy,reported,total,data_offset;
	uint64_t timeout,deadline=0;
	bool peek,auxdata;
	int r=0;
	if(received)*received=0;
	if(!endpoint||!message)RET(EINVAL);
	if(message->flags&~(
		MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC|MSG_CMSG_CLOEXEC
	))RET(EOPNOTSUPP);
	peek=has_bit(message->flags,MSG_PEEK);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	CHKRET(mutex_lock(&endpoint->receive_lock));
	retry:
	spinlock_lock(&endpoint->lock);
	while(!endpoint->receive_used){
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
	packet_ring_copy_out(endpoint,endpoint->receive_head,&record,sizeof(record));
	if(record.length>PACKET_SOCKET_BUFFER-sizeof(packet_record)-PACKET_RECORD_ALIGN){
		endpoint->receive_head=0;
		endpoint->receive_tail=0;
		endpoint->receive_used=0;
		r=EIO;
		goto done;
	}
	total=packet_record_size(record.length);
	if(total>endpoint->receive_used||total>PACKET_SOCKET_BUFFER){
		endpoint->receive_head=0;
		endpoint->receive_tail=0;
		endpoint->receive_used=0;
		r=EIO;
		goto done;
	}
	spinlock_unlock(&endpoint->lock);
	if(record.length){
		data=malloc(record.length);
		if(!data){
			r=ENOMEM;
			goto unlocked;
		}
	}
	spinlock_lock(&endpoint->lock);
	if(!endpoint->receive_used){
		spinlock_unlock(&endpoint->lock);
		free(data);
		data=NULL;
		goto retry;
	}
	packet_ring_copy_out(endpoint,endpoint->receive_head,&current,sizeof(current));
	if(memcmp(&current,&record,sizeof(record))){
		spinlock_unlock(&endpoint->lock);
		free(data);
		data=NULL;
		goto retry;
	}
	data_offset=(endpoint->receive_head+sizeof(record))%PACKET_SOCKET_BUFFER;
	if(record.length)packet_ring_copy_out(endpoint,data_offset,data,record.length);
	if(!peek){
		endpoint->receive_head=(endpoint->receive_head+total)%PACKET_SOCKET_BUFFER;
		endpoint->receive_used-=total;
		if(!endpoint->receive_used)endpoint->receive_head=endpoint->receive_tail;
	}
	auxdata=endpoint->auxdata;
	spinlock_unlock(&endpoint->lock);
	copy=MIN(message->length,(size_t)record.length);
	if(copy<record.length)message->result_flags|=MSG_TRUNC;
	if(message->has_name)packet_address_store(&message->name,&record.address);
	if(copy&&socket_message_write(message,0,data,copy)!=0){
		r=EFAULT;
		goto unlocked;
	}
	if(auxdata&&(r=packet_auxdata(message,&record))!=0)goto unlocked;
	reported=has_bit(message->flags,MSG_TRUNC)?record.length:copy;
	if(received)*received=reported;
	free(data);
	mutex_unlock(&endpoint->receive_lock);
	return 0;
	done:
	spinlock_unlock(&endpoint->lock);
	unlocked:
	free(data);
	mutex_unlock(&endpoint->receive_lock);
	if(r)return SETERR(r);
	return 0;
}

uint32_t packet_poll(socket*sock,poll_table*table){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t mask=0;
	if(unlikely(!endpoint))return POLLNVAL;
	poll_wait_key(sock->file,&endpoint->read_wait,table,POLLIN|POLLRDNORM|POLLERR|POLLHUP);
	spinlock_lock(&endpoint->lock);
	if(endpoint->receive_used)mask|=POLLIN|POLLRDNORM;
	if(endpoint->closed)mask|=POLLHUP;
	else mask|=POLLOUT|POLLWRNORM;
	spinlock_unlock(&endpoint->lock);
	return mask;
}

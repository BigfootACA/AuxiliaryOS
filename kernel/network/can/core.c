/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * CAN link-layer dispatch and RAW socket receive queues.
 */

#define TAG "can"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<poll.h>
#include<sys/socket.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/net/can.h>
#include<kernel/net/netdevice.h>
#include<kernel/time/timer.h>
#include<platform.h>

static spinlock can_lock=spinlock_initiator;
static can_raw_endpoint*can_endpoints;

static bool can_frame_valid(const void*data,size_t length){
	const struct can_frame*frame=data;
	const struct canfd_frame*fd=data;
	if(!data||(length!=sizeof(*frame)&&length!=sizeof(*fd)))return false;
	if(length==sizeof(*frame))return frame->len<=CAN_MAX_DLEN;
	return fd->len<=CANFD_MAX_DLEN;
}

static bool can_filter_match(
	const can_raw_endpoint*endpoint,canid_t can_id
){
	bool matched=false;
	if(!endpoint->filter_count)return false;
	for(size_t i=0;i<endpoint->filter_count;i++){
		const struct can_filter*filter=&endpoint->filters[i].filter;
		bool one=((can_id^filter->can_id)&filter->can_mask)==0;
		if(filter->can_id&CAN_INV_FILTER)one=!one;
		if(endpoint->join_filters){
			if(!one)return false;
			matched=true;
		}else if(one)return true;
	}
	return matched;
}

static bool can_endpoint_match_locked(
	can_raw_endpoint*endpoint,net_device*dev,size_t length,
	canid_t can_id,bool outgoing,void*origin
){
	if(endpoint->closed)return false;
	if(!endpoint->bound)return false;
	if(endpoint->bound_dev&&endpoint->bound_dev!=dev)return false;
	if(endpoint->ifindex&&endpoint->ifindex!=dev->ifindex)return false;
	if(length==sizeof(struct canfd_frame)&&!endpoint->fd_frames)return false;
	if(outgoing&&origin==endpoint&&!endpoint->recv_own_msgs)return false;
	if(can_id&CAN_ERR_FLAG)
		return endpoint->error_filter&&(can_id&endpoint->error_filter);
	if(!endpoint->filter_count)return false;
	return can_filter_match(endpoint,can_id);
}

static void can_endpoint_users_put(can_raw_endpoint*endpoint){
	spinlock_lock(&endpoint->lock);
	WARN_ON(!endpoint->users);
	if(endpoint->users)endpoint->users--;
	spinlock_unlock(&endpoint->lock);
}

static int can_enqueue(
	can_raw_endpoint*endpoint,net_device*dev,const void*data,size_t length,
	bool outgoing,bool own
){
	can_raw_packet*packet;
	if(length>CANFD_MTU||!can_frame_valid(data,length))RET(EINVAL);
	if(!(packet=zalloc(sizeof(*packet))))RET(ENOMEM);
	packet->address=(struct sockaddr_can){
		.can_family=AF_CAN,
		.can_ifindex=(int)dev->ifindex,
	};
	packet->length=length;
	packet->outgoing=outgoing;
	packet->own=own;
	memcpy(packet->data,data,length);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		free(packet);
		RET(EBADF);
	}
	if(endpoint->receive_count>=CAN_SOCKET_QUEUE_MAX){
		spinlock_unlock(&endpoint->lock);
		free(packet);
		RET(ENOBUFS);
	}
	list_queue_push(&endpoint->receive,&packet->node);
	endpoint->receive_count++;
	wait_queue_wake(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static int can_packet_receive(
	net_device*dev,uint16_t protocol,const void*data,size_t length,
	const net_packet_info*info,void*private
){
	can_raw_endpoint*selected[CAN_SOCKET_QUEUE_MAX];
	can_raw_endpoint*endpoint;
	canid_t can_id;
	bool outgoing=info&&info->outgoing;
	void*origin=info?info->origin:NULL;
	size_t count=0;
	int result=ENOPROTOOPT;
	(void)private;
	if(protocol!=CAN_NET_PROTOCOL||dev->type!=ARPHRD_CAN)return ENOPROTOOPT;
	if(!can_frame_valid(data,length))return EPROTO;
	memcpy(&can_id,data,sizeof(can_id));
	spinlock_lock(&can_lock);
	for(endpoint=can_endpoints;endpoint&&count<ARRAY_SIZE(selected);endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(can_endpoint_match_locked(endpoint,dev,length,can_id,outgoing,origin)){
			endpoint->users++;
			selected[count++]=endpoint;
		}
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&can_lock);
	for(size_t i=0;i<count;i++){
		if(can_enqueue(selected[i],dev,data,length,outgoing,outgoing&&origin==selected[i])==0)result=0;
		can_endpoint_users_put(selected[i]);
	}
	return result;
}

static net_packet_handler can_packet_handler={
	.protocol=CAN_NET_PROTOCOL,
	.receive=can_packet_receive,
	.receive_outgoing=true,
};

static void can_netdev_unregister(net_device*dev){
	can_raw_endpoint*selected[CAN_SOCKET_QUEUE_MAX],*endpoint;
	size_t count;
	if(unlikely(!dev||dev->type!=ARPHRD_CAN))return;
	for(;;){
		count=0;
		spinlock_lock(&can_lock);
		for(endpoint=can_endpoints;endpoint&&count<ARRAY_SIZE(selected);endpoint=endpoint->next){
			spinlock_lock(&endpoint->lock);
			if(!endpoint->closed&&endpoint->bound_dev==dev){
				endpoint->users++;
				selected[count++]=endpoint;
			}
			spinlock_unlock(&endpoint->lock);
		}
		spinlock_unlock(&can_lock);
		if(!count)break;
		for(size_t i=0;i<count;i++){
			can_raw_filter*filters=NULL;
			net_device*bound=NULL;
			endpoint=selected[i];
			spinlock_lock(&endpoint->lock);
			if(endpoint->bound_dev==dev){
				bound=endpoint->bound_dev;
				endpoint->bound_dev=NULL;
				endpoint->ifindex=0;
				endpoint->bound=false;
				filters=endpoint->filters;
				endpoint->filters=NULL;
				endpoint->filter_count=0;
				if(endpoint->owner){
					spinlock_lock(&endpoint->owner->lock);
					endpoint->owner->error=ENODEV;
					spinlock_unlock(&endpoint->owner->lock);
				}
				wait_queue_wake_all(&endpoint->read_wait);
			}
			spinlock_unlock(&endpoint->lock);
			if(bound)netdev_put(bound);
			free(filters);
			can_endpoint_users_put(endpoint);
		}
	}
}

static netdev_unregister_notifier can_netdev_notifier={
	.notify=can_netdev_unregister,
};

int can_register_packet_handler(void){
	int r;
	CHKRET(net_packet_handler_register(&can_packet_handler));
	if((r=netdev_register_unregister_notifier(&can_netdev_notifier))!=0){
		(void)net_packet_handler_unregister(&can_packet_handler);
		return SETERR(r);
	}
	return 0;
}

int can_receive(net_device*dev,const void*frame,size_t length){
	if(!dev||dev->type!=ARPHRD_CAN)RET(EAFNOSUPPORT);
	return netdev_receive(dev,CAN_NET_PROTOCOL,frame,length);
}

int can_receive_outgoing(
	net_device*dev,const void*frame,size_t length,void*origin
){
	net_packet_info info={
		.outgoing=true,
		.origin=origin,
	};
	if(!dev||dev->type!=ARPHRD_CAN)RET(EAFNOSUPPORT);
	return netdev_packet_outgoing(
		dev,CAN_NET_PROTOCOL,frame,length,&info
	);
}

static int can_address_read(
	const socket_address*address,struct sockaddr_can*out
){
	if(!address||!out||address->length<sizeof(*out))RET(EINVAL);
	memcpy(out,address->data,sizeof(*out));
	if(out->can_family!=AF_CAN||out->can_ifindex<0)RET(EINVAL);
	return 0;
}

static void can_address_store(
	socket_address*address,const struct sockaddr_can*value
){
	memzero(address,sizeof(*address));
	address->length=sizeof(*value);
	memcpy(address->data,value,sizeof(*value));
}

static void can_endpoint_detach(can_raw_endpoint*endpoint){
	can_raw_endpoint**at;
	spinlock_lock(&can_lock);
	for(at=&can_endpoints;*at&&*at!=endpoint;at=&(*at)->next);
	if(*at){
		*at=endpoint->next;
		endpoint->next=NULL;
	}
	spinlock_unlock(&can_lock);
	for(;;){
		unsigned users;
		spinlock_lock(&endpoint->lock);
		users=endpoint->users;
		spinlock_unlock(&endpoint->lock);
		if(!users)break;
		cpu_relax();
	}
}

int can_raw_release(socket*sock){
	can_raw_endpoint*endpoint=sock?sock->private:NULL;
	list*node;
	net_device*dev;
	can_raw_filter*filters;
	if(!endpoint)return 0;
	sock->private=NULL;
	can_endpoint_detach(endpoint);
	spinlock_lock(&endpoint->lock);
	endpoint->closed=true;
	dev=endpoint->bound_dev;
	endpoint->bound_dev=NULL;
	endpoint->ifindex=0;
	endpoint->bound=false;
	filters=endpoint->filters;
	endpoint->filters=NULL;
	endpoint->filter_count=0;
	wait_queue_wake_all(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	if(dev)netdev_put(dev);
	free(filters);
	while((node=list_queue_pop(&endpoint->receive))){
		container_val(packet,node,can_raw_packet,node);
		free(packet);
	}
	free(endpoint);
	return 0;
}

int can_raw_socket_create(socket*sock,int protocol){
	can_raw_endpoint*endpoint;
	if(!sock)RET(EINVAL);
	if(protocol<0||protocol>=CAN_NPROTO)RET(EINVAL);
	if(protocol!=CAN_RAW)RET(EPROTONOSUPPORT);
	if(sock->type!=SOCK_RAW)RET(EPROTOTYPE);
	if(!(endpoint=zalloc(sizeof(*endpoint))))RET(ENOMEM);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->receive_lock,"can-raw-receive");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("can-raw-read");
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->owner=sock;
	endpoint->loopback=true;
	endpoint->filters=zalloc(sizeof(*endpoint->filters));
	if(!endpoint->filters){
		free(endpoint);
		RET(ENOMEM);
	}
	endpoint->filter_count=1;
	spinlock_lock(&can_lock);
	endpoint->next=can_endpoints;
	can_endpoints=endpoint;
	spinlock_unlock(&can_lock);
	sock->private=endpoint;
	return 0;
}

int can_raw_bind(socket*sock,const socket_address*address){
	can_raw_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_can can;
	net_device*dev=NULL,*old=NULL,*locked=NULL;
	int r=0;
	if(!endpoint)RET(EINVAL);
	CHKRET(can_address_read(address,&can));
	if(can.can_ifindex){
		dev=netdev_get_by_index((uint32_t)can.can_ifindex);
		if(!dev)RET(ENODEV);
		if((r=mutex_lock(&dev->lifecycle_lock))!=0){
			netdev_put(dev);
			return SETERR(r);
		}
		locked=dev;
		if(!dev->registered||dev->type!=ARPHRD_CAN){
			r=ENODEV;
			goto done;
		}
	}
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else{
		old=endpoint->bound_dev;
		endpoint->bound_dev=dev;
		endpoint->ifindex=(uint32_t)can.can_ifindex;
		endpoint->bound=true;
		dev=NULL;
	}
	spinlock_unlock(&endpoint->lock);
done:
	if(locked)mutex_unlock(&locked->lifecycle_lock);
	if(old)netdev_put(old);
	if(dev)netdev_put(dev);
	if(r)return SETERR(r);
	return 0;
}

int can_raw_getname(socket*sock,socket_address*address,bool peer){
	can_raw_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_can can={.can_family=AF_CAN};
	if(!endpoint||!address)RET(EINVAL);
	if(peer)RET(EOPNOTSUPP);
	spinlock_lock(&endpoint->lock);
	can.can_ifindex=(int)endpoint->ifindex;
	spinlock_unlock(&endpoint->lock);
	can_address_store(address,&can);
	return 0;
}

int can_raw_sendmsg(socket*sock,socket_message*message,size_t*sent){
	can_raw_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_can address;
	net_device_info info;
	net_device*dev=NULL;
	uint8_t frame[CANFD_MTU];
	uint32_t ifindex,bound;
	size_t length;
	bool loopback;
	int r;
	if(sent)*sent=0;
	if(!endpoint||!message)RET(EINVAL);
	if(message->flags&~(MSG_DONTWAIT|MSG_NOSIGNAL))RET(EOPNOTSUPP);
	if(message->has_name){
		CHKRET(can_address_read(&message->name,&address));
		ifindex=(uint32_t)address.can_ifindex;
	}else{
		memzero(&address,sizeof(address));
		spinlock_lock(&endpoint->lock);
		ifindex=endpoint->ifindex;
		dev=netdev_get(endpoint->bound_dev);
		spinlock_unlock(&endpoint->lock);
	}
	bound=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	if(bound&&ifindex&&bound!=ifindex){
		r=EINVAL;
		goto done;
	}
	if(!ifindex)ifindex=bound;
	if(!ifindex){
		r=ENXIO;
		goto done;
	}
	if(!dev){
		dev=netdev_get_by_index(ifindex);
		if(!dev){
			r=ENXIO;
			goto done;
		}
	}
	if((r=netdev_get_info(dev,&info))!=0)goto done;
	spinlock_lock(&endpoint->lock);
	if(message->length==CAN_MTU||(endpoint->fd_frames&&message->length==CANFD_MTU)){
		length=message->length;
		loopback=endpoint->loopback;
	}else{
		spinlock_unlock(&endpoint->lock);
		r=EINVAL;
		goto done;
	}
	spinlock_unlock(&endpoint->lock);
	if(socket_message_read(message,0,frame,length)!=0){
		r=EFAULT;
		goto done;
	}
	if(!can_frame_valid(frame,length)){
		r=EINVAL;
		goto done;
	}
	if(info.type!=ARPHRD_CAN){
		r=EINVAL;
		goto done;
	}
	if(length>info.mtu){
		r=EMSGSIZE;
		goto done;
	}
	if(length==CANFD_MTU)((struct canfd_frame*)frame)->flags|=CANFD_FDF;
	r=netdev_xmit(dev,frame,length);
	if(!r&&loopback)(void)can_receive_outgoing(dev,frame,length,endpoint);
done:
	if(dev)netdev_put(dev);
	if(!r&&sent)*sent=message->length;
	if(r)return SETERR(r);
	return 0;
}

int can_raw_recvmsg(socket*sock,socket_message*message,size_t*received){
	can_raw_endpoint*endpoint=sock?sock->private:NULL;
	list*node;
	uint64_t timeout,deadline=0;
	size_t copy,reported;
	int r=0;
	if(received)*received=0;
	if(!endpoint||!message)RET(EINVAL);
	if(message->flags&~(
		MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC|MSG_CMSG_CLOEXEC
	))RET(EOPNOTSUPP);
	timeout=socket_receive_timeout_ms(sock);
	if(timeout){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
	}
	CHKRET(mutex_lock(&endpoint->receive_lock));
	spinlock_lock(&endpoint->lock);
	while(!endpoint->receive.head){
		if(endpoint->closed){
			r=ENETDOWN;
			goto done;
		}
		if(has_bit(message->flags,MSG_DONTWAIT)){
			r=EAGAIN;
			goto done;
		}
		if(deadline){
			uint64_t now=timer_read_milliseconds();
			if(now>=deadline)r=EAGAIN;
			else r=wait_queue_wait_guarded_timeout(
				&endpoint->read_wait,&endpoint->lock,deadline-now
			);
		}else r=wait_queue_wait_guarded(&endpoint->read_wait,&endpoint->lock);
		if(r)goto done;
	}
	node=endpoint->receive.head;
	container_val(packet,node,can_raw_packet,node);
	copy=MIN(message->length,packet->length);
	if(copy<packet->length)message->result_flags|=MSG_TRUNC;
	if(packet->outgoing)message->result_flags|=MSG_DONTROUTE;
	if(packet->own)message->result_flags|=MSG_CONFIRM;
	if(message->has_name)can_address_store(&message->name,&packet->address);
	if(copy&&socket_message_write(message,0,packet->data,copy)!=0){
		r=EFAULT;
		goto done;
	}
	reported=has_bit(message->flags,MSG_TRUNC)?packet->length:copy;
	if(received)*received=reported;
	if(!has_bit(message->flags,MSG_PEEK)){
		list_queue_pop(&endpoint->receive);
		if(endpoint->receive_count)endpoint->receive_count--;
		free(packet);
	}
	spinlock_unlock(&endpoint->lock);
	mutex_unlock(&endpoint->receive_lock);
	return 0;
done:
	spinlock_unlock(&endpoint->lock);
	mutex_unlock(&endpoint->receive_lock);
	if(r)return SETERR(r);
	return 0;
}

uint32_t can_raw_poll(socket*sock,poll_table*table){
	can_raw_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t mask=0;
	if(!endpoint)return POLLNVAL;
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

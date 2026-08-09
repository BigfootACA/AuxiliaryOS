/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible AF_PACKET sockets.
 */

#define TAG "packet"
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
#include<net/if.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/atomic.h>
#include<kernel/ethernet.h>
#include<kernel/log.h>
#include<kernel/netdevice.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/socket.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/poll.h>
#include<kernel/sync.h>

#define PACKET_SOCKET_MAX 64U
#define PACKET_SOCKET_BUFFER (64U*1024U)
#define PACKET_RECORD_ALIGN (sizeof(uintn_t)-1U)

typedef struct packet_endpoint packet_endpoint;
typedef struct packet_membership packet_membership;

typedef struct packet_record{
	struct sockaddr_ll address;
	uint32_t length;
	uint16_t network_offset;
	uint16_t reserved;
}packet_record;

struct packet_membership{
	packet_membership*next;
	struct packet_mreq request;
};

struct packet_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex receive_lock;
	mutex control_lock;
	wait_queue read_wait;
	packet_endpoint*next;
	packet_membership*memberships;
	uint8_t*receive_buffer;
	size_t receive_head;
	size_t receive_tail;
	size_t receive_used;
	uint32_t ifindex;
	uint16_t protocol;
	uint8_t type;
	uint8_t version;
	uint32_t packets;
	uint32_t drops;
	uint32_t copy_threshold;
	uint32_t reserve;
	bool auxdata;
	bool origdev;
	bool loss;
	bool ignore_outgoing;
	bool qdisc_bypass;
	bool closed;
};

static uint32_t packet_membership_flag(unsigned short type){
	return type==PACKET_MR_PROMISC||type==PACKET_MR_UNICAST?
		NETDEV_F_PROMISC:NETDEV_F_ALLMULTI;
}

static spinlock packet_lock=spinlock_initiator;
static packet_endpoint*packet_endpoints;
static size_t packet_endpoint_count;

static size_t packet_record_size(size_t length){
	return (sizeof(packet_record)+length+PACKET_RECORD_ALIGN)&~PACKET_RECORD_ALIGN;
}

static void packet_ring_copy_out(
	const packet_endpoint*endpoint,size_t offset,void*out,size_t length
){
	size_t first=MIN(length,PACKET_SOCKET_BUFFER-offset);
	if(first)memcpy(out,endpoint->receive_buffer+offset,first);
	if(length>first)memcpy((uint8_t*)out+first,endpoint->receive_buffer,length-first);
}

static void packet_ring_copy_in(
	packet_endpoint*endpoint,const void*data,size_t length
){
	size_t first=MIN(length,PACKET_SOCKET_BUFFER-endpoint->receive_tail);
	if(first)memcpy(endpoint->receive_buffer+endpoint->receive_tail,data,first);
	if(length>first)memcpy(endpoint->receive_buffer,(const uint8_t*)data+first,length-first);
	endpoint->receive_tail=(endpoint->receive_tail+length)%PACKET_SOCKET_BUFFER;
}

static packet_endpoint*packet_endpoint_get(packet_endpoint*endpoint){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

static void packet_endpoint_put(packet_endpoint*endpoint){
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	free(endpoint->receive_buffer);
	free(endpoint);
}

static packet_endpoint*packet_endpoint_new(uint8_t type,uint16_t protocol){
	packet_endpoint*endpoint;
	if(!(endpoint=zalloc(sizeof(*endpoint))))return NULL;
	if(!(endpoint->receive_buffer=malloc(PACKET_SOCKET_BUFFER))){
		free(endpoint);
		return NULL;
	}
	atomic_set(&endpoint->refs,1);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->receive_lock,"packet-receive");
	mutex_init(&endpoint->control_lock,"packet-control");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("packet-read");
	endpoint->protocol=protocol;
	endpoint->type=type;
	endpoint->version=TPACKET_V1;
	spinlock_lock(&packet_lock);
	if(packet_endpoint_count>=PACKET_SOCKET_MAX){
		spinlock_unlock(&packet_lock);
		packet_endpoint_put(endpoint);
		SETERR(ENFILE);
		return NULL;
	}
	endpoint->next=packet_endpoints;
	packet_endpoints=endpoint;
	packet_endpoint_count++;
	packet_endpoint_get(endpoint);
	spinlock_unlock(&packet_lock);
	return endpoint;
}

static void packet_endpoint_remove(packet_endpoint*endpoint){
	packet_endpoint**at;
	bool removed=false;
	spinlock_lock(&packet_lock);
	for(at=&packet_endpoints;*at&&*at!=endpoint;at=&(*at)->next);
	if(*at){
		*at=endpoint->next;
		endpoint->next=NULL;
		packet_endpoint_count--;
		removed=true;
	}
	spinlock_unlock(&packet_lock);
	if(removed)packet_endpoint_put(endpoint);
}

static int packet_enqueue(
	packet_endpoint*endpoint,const struct sockaddr_ll*address,
	const void*link_header,size_t link_length,
	const void*payload,size_t payload_length
){
	packet_record record={.address=*address};
	size_t length,total,padding;
	if(endpoint->type==SOCK_DGRAM)link_length=0;
	if(link_length>UINT32_MAX||payload_length>UINT32_MAX-link_length)
		RET(EMSGSIZE);
	if((link_length&&!link_header)||(!payload&&payload_length))RET(EINVAL);
	length=link_length+payload_length;
	total=packet_record_size(length);
	if(total>PACKET_SOCKET_BUFFER)RET(EMSGSIZE);
	record.length=(uint32_t)length;
	record.network_offset=(uint16_t)MIN(link_length,(size_t)UINT16_MAX);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){spinlock_unlock(&endpoint->lock);RET(EBADF);}
	endpoint->packets++;
	if(total>PACKET_SOCKET_BUFFER-endpoint->receive_used){
		endpoint->drops++;
		spinlock_unlock(&endpoint->lock);
		RET(ENOBUFS);
	}
	packet_ring_copy_in(endpoint,&record,sizeof(record));
	if(link_length)packet_ring_copy_in(endpoint,link_header,link_length);
	if(payload_length)packet_ring_copy_in(endpoint,payload,payload_length);
	padding=total-sizeof(record)-length;
	if(padding){
		static const uint8_t zero[sizeof(uintn_t)]={0};
		packet_ring_copy_in(endpoint,zero,padding);
	}
	endpoint->receive_used+=total;
	wait_queue_wake(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static bool packet_endpoint_matches(
	packet_endpoint*endpoint,uint32_t ifindex,uint16_t protocol,bool outgoing
){
	return !endpoint->closed&&endpoint->protocol!=0&&
		(endpoint->protocol==ETH_P_ALL||endpoint->protocol==protocol)&&
		(!endpoint->ifindex||endpoint->ifindex==ifindex)&&
		(!outgoing||!endpoint->ignore_outgoing);
}

static int packet_receive(
	net_device*dev,uint16_t protocol,const void*data,size_t length,
	const net_packet_info*packet_info,void*private
){
	packet_endpoint*selected[PACKET_SOCKET_MAX];
	packet_endpoint*endpoint;
	struct sockaddr_ll address={0};
	net_device_info device_info;
	const void*link_header=NULL;
	size_t link_length=0,count=0;
	bool outgoing=packet_info&&packet_info->outgoing,delivered=false,matched=false;
	(void)private;
	if(packet_info&&packet_info->packet_type==PACKET_LOOPBACK)return ENOPROTOOPT;
	if(netdev_get_info(dev,&device_info)!=0)return ENOPROTOOPT;
	address.sll_family=AF_PACKET;
	address.sll_protocol=htons(protocol);
	address.sll_ifindex=(int)device_info.ifindex;
	address.sll_hatype=device_info.type;
	address.sll_pkttype=packet_info?packet_info->packet_type:PACKET_HOST;
	if(packet_info){
		address.sll_halen=(unsigned char)MIN(
			packet_info->source_address_length,sizeof(address.sll_addr)
		);
		if(address.sll_halen&&packet_info->source_address)
			memcpy(address.sll_addr,packet_info->source_address,address.sll_halen);
		link_header=packet_info->link_header;
		link_length=packet_info->link_header_length;
	}
	spinlock_lock(&packet_lock);
	for(endpoint=packet_endpoints;endpoint;endpoint=endpoint->next){
		spinlock_lock(&endpoint->lock);
		if(packet_endpoint_matches(
			endpoint,device_info.ifindex,protocol,outgoing
		)){
			if(!outgoing||packet_info->origin!=endpoint){
				selected[count++]=packet_endpoint_get(endpoint);
				matched=true;
			}
		}
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&packet_lock);
	for(size_t i=0;i<count;i++){
		if(packet_enqueue(
			selected[i],&address,link_header,link_length,data,length
		)==0)delivered=true;
		packet_endpoint_put(selected[i]);
	}
	return delivered||matched?0:ENOPROTOOPT;
}

static net_packet_handler packet_handler={
	.protocol=NET_PROTOCOL_ALL,
	.receive=packet_receive,
	.receive_outgoing=true,
};

static int packet_address_read(
	const socket_address*address,struct sockaddr_ll*out
){
	if(!address||!out||address->length<sizeof(*out))RET(EINVAL);
	memcpy(out,address->data,sizeof(*out));
	if(out->sll_family!=AF_PACKET)RET(EINVAL);
	if(out->sll_ifindex<0||out->sll_halen>sizeof(out->sll_addr))RET(EINVAL);
	return 0;
}

static void packet_address_store(
	socket_address*address,const struct sockaddr_ll*value
){
	memzero(address,sizeof(*address));
	address->length=sizeof(*value);
	memcpy(address->data,value,sizeof(*value));
}

static int packet_release(socket*sock){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	packet_membership*memberships,*membership;
	if(!endpoint)return 0;
	sock->private=NULL;
	spinlock_lock(&endpoint->lock);
	endpoint->closed=true;
	endpoint->receive_head=endpoint->receive_tail=endpoint->receive_used=0;
	wait_queue_wake(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	packet_endpoint_remove(endpoint);
	(void)mutex_lock(&endpoint->control_lock);
	memberships=endpoint->memberships;
	endpoint->memberships=NULL;
	mutex_unlock(&endpoint->control_lock);
	while((membership=memberships)){
		net_device*dev;
		uint32_t flag=packet_membership_flag(membership->request.mr_type);
		memberships=membership->next;
		if((dev=netdev_get_by_index((uint32_t)membership->request.mr_ifindex))){
			(void)netdev_change_rx_mode(dev,flag,-1);
			netdev_put(dev);
		}
		free(membership);
	}
	packet_endpoint_put(endpoint);
	return 0;
}

static int packet_bind(socket*sock,const socket_address*address){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_ll ll;
	net_device*dev=NULL;
	int r;
	if(!endpoint)RET(EINVAL);
	CHKRET(packet_address_read(address,&ll));
	if(ll.sll_ifindex&&!(dev=netdev_get_by_index((uint32_t)ll.sll_ifindex)))
		return errno?:ENODEV;
	if(dev)netdev_put(dev);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else{
		endpoint->ifindex=(uint32_t)ll.sll_ifindex;
		if(ll.sll_protocol)endpoint->protocol=ntohs(ll.sll_protocol);
		r=0;
	}
	spinlock_unlock(&endpoint->lock);
	return r?SETERR(r):0;
}

static int packet_getname(socket*sock,socket_address*address,bool peer){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_ll ll={.sll_family=AF_PACKET};
	net_device*dev=NULL;
	net_device_info info;
	if(!endpoint||!address)RET(EINVAL);
	if(peer)RET(EOPNOTSUPP);
	spinlock_lock(&endpoint->lock);
	ll.sll_protocol=htons(endpoint->protocol);
	ll.sll_ifindex=(int)endpoint->ifindex;
	spinlock_unlock(&endpoint->lock);
	if(ll.sll_ifindex&&(dev=netdev_get_by_index((uint32_t)ll.sll_ifindex))){
		if(netdev_get_info(dev,&info)==0){
			ll.sll_hatype=info.type;
			ll.sll_halen=(unsigned char)MIN(info.addr_len,sizeof(ll.sll_addr));
			memcpy(ll.sll_addr,info.dev_addr,ll.sll_halen);
		}
		netdev_put(dev);
	}
	packet_address_store(address,&ll);
	address->length=offsetof(struct sockaddr_ll,sll_addr)+ll.sll_halen;
	return 0;
}

static int packet_send_raw(
	net_device*dev,uint16_t protocol,const uint8_t*frame,size_t length,
	void*origin
){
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
	(void)netdev_packet_outgoing(
		dev,protocol,frame+ETH_HLEN,length-ETH_HLEN,&packet_info
	);
	return 0;
}

static int packet_sendmsg(socket*sock,socket_message*message,size_t*sent){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_ll ll={.sll_family=AF_PACKET};
	net_device_info info;
	net_device*dev;
	uint8_t*payload;
	uint16_t protocol;
	uint32_t ifindex;
	uint8_t type;
	int r;
	if(sent)*sent=0;
	if(!endpoint||!message)RET(EINVAL);
	if(message->flags&~(MSG_DONTWAIT|MSG_DONTROUTE|MSG_NOSIGNAL))RET(EOPNOTSUPP);
	if(!message->length)RET(EINVAL);
	if(message->has_name)CHKRET(packet_address_read(&message->name,&ll));
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){spinlock_unlock(&endpoint->lock);RET(EBADF);}
	if(message->has_name){
		ifindex=(uint32_t)ll.sll_ifindex;
		protocol=ntohs(ll.sll_protocol);
	}else{
		ifindex=endpoint->ifindex;
		protocol=endpoint->protocol;
	}
	type=endpoint->type;
	spinlock_unlock(&endpoint->lock);
	if(type==SOCK_DGRAM&&!message->has_name)RET(EDESTADDRREQ);
	if(!ifindex)RET(ENXIO);
	if(!(dev=netdev_get_by_index(ifindex)))return errno?:ENXIO;
	if(netdev_get_info(dev,&info)!=0){r=errno?:ENODEV;goto done;}
	if(message->length>info.mtu+(type==SOCK_RAW?ETH_HLEN:0)){r=EMSGSIZE;goto done;}
	if(!(payload=malloc(message->length))){r=ENOMEM;goto done;}
	if(socket_message_read(message,0,payload,message->length)!=0){r=EFAULT;goto free;}
	if(type==SOCK_RAW)
		r=packet_send_raw(dev,protocol,payload,message->length,endpoint);
	else if(info.type!=ARPHRD_ETHER)r=EAFNOSUPPORT;
	else if(!protocol)r=EDESTADDRREQ;
	else r=ethernet_xmit_from(
		dev,ll.sll_addr,protocol,payload,message->length,endpoint
	);
	free:
	free(payload);
	done:
	netdev_put(dev);
	if(!r&&sent)*sent=message->length;
	return r?SETERR(r):0;
}

static int packet_auxdata(
	socket_message*message,const packet_record*record
){
	struct cmsghdr header={
		.cmsg_len=CMSG_LEN(sizeof(struct tpacket_auxdata)),
		.cmsg_level=SOL_PACKET,
		.cmsg_type=PACKET_AUXDATA,
	};
	struct tpacket_auxdata aux={
		.tp_status=TP_STATUS_USER,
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
	if(socket_buffer_write(&message->control,0,&header,sizeof(header))!=0||
	   socket_buffer_write(
		&message->control,CMSG_ALIGN(sizeof(header)),&aux,sizeof(aux)
	   )!=0)RET(EFAULT);
	if(space>header.cmsg_len){
		static const uint8_t zero[sizeof(size_t)]={0};
		if(socket_buffer_write(
			&message->control,header.cmsg_len,zero,space-header.cmsg_len
		)!=0)RET(EFAULT);
	}
	message->control_length=space;
	return 0;
}

static int packet_recvmsg(socket*sock,socket_message*message,size_t*received){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	packet_record record,current;
	uint8_t*data=NULL;
	size_t copy,reported,total,data_offset;
	bool peek,auxdata;
	int r=0;
	if(received)*received=0;
	if(!endpoint||!message)RET(EINVAL);
	if(message->flags&~(MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC))RET(EOPNOTSUPP);
	peek=has_bit(message->flags,MSG_PEEK);
	CHKRET(mutex_lock(&endpoint->receive_lock));
	retry:
	spinlock_lock(&endpoint->lock);
	while(!endpoint->receive_used){
		if(endpoint->closed)goto done;
		if(has_bit(message->flags,MSG_DONTWAIT)){r=EAGAIN;goto done;}
		if((r=wait_queue_wait_guarded(&endpoint->read_wait,&endpoint->lock))!=0)
			goto done;
	}
	packet_ring_copy_out(endpoint,endpoint->receive_head,&record,sizeof(record));
	total=packet_record_size(record.length);
	if(total>endpoint->receive_used||total>PACKET_SOCKET_BUFFER){
		endpoint->receive_head=endpoint->receive_tail=endpoint->receive_used=0;
		r=EIO;
		goto done;
	}
	spinlock_unlock(&endpoint->lock);
	if(record.length&&!(data=malloc(record.length))){r=ENOMEM;goto unlocked;}
	spinlock_lock(&endpoint->lock);
	if(!endpoint->receive_used){
		spinlock_unlock(&endpoint->lock);
		free(data),data=NULL;
		goto retry;
	}
	packet_ring_copy_out(endpoint,endpoint->receive_head,&current,sizeof(current));
	if(memcmp(&current,&record,sizeof(record))){
		spinlock_unlock(&endpoint->lock);
		free(data),data=NULL;
		goto retry;
	}
	data_offset=(endpoint->receive_head+sizeof(record))%PACKET_SOCKET_BUFFER;
	if(record.length)packet_ring_copy_out(endpoint,data_offset,data,record.length);
	if(!peek){
		endpoint->receive_head=(endpoint->receive_head+total)%PACKET_SOCKET_BUFFER;
		endpoint->receive_used-=total;
		if(!endpoint->receive_used)
			endpoint->receive_head=endpoint->receive_tail;
	}
	auxdata=endpoint->auxdata;
	spinlock_unlock(&endpoint->lock);
	copy=MIN(message->length,(size_t)record.length);
	if(copy<record.length)message->result_flags|=MSG_TRUNC;
	if(message->has_name)packet_address_store(&message->name,&record.address);
	if(message->has_name)
		message->name.length=offsetof(struct sockaddr_ll,sll_addr)+
			record.address.sll_halen;
	if(copy&&socket_message_write(message,0,data,copy)!=0){r=EFAULT;goto unlocked;}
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
	return r?SETERR(r):0;
}

static uint32_t packet_poll(socket*sock,poll_table*table){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t mask=0;
	if(unlikely(!endpoint))return POLLNVAL;
	poll_wait(sock->file,&endpoint->read_wait,table);
	spinlock_lock(&endpoint->lock);
	if(endpoint->receive_used)mask|=POLLIN|POLLRDNORM;
	if(endpoint->closed)mask|=POLLHUP;
	else mask|=POLLOUT|POLLWRNORM;
	spinlock_unlock(&endpoint->lock);
	return mask;
}

static int packet_option_read_int(const socket_buffer*value,int*out){
	if(!value||!out||value->length<sizeof(*out))RET(EINVAL);
	return socket_buffer_read(value,0,out,sizeof(*out));
}

static int packet_option_write(
	socket_buffer*value,socklen_t*length,const void*data,size_t size
){
	size_t copy;
	if(!value||!length||(!data&&size))RET(EINVAL);
	copy=MIN((size_t)*length,size);
	if(copy&&socket_buffer_write(value,0,data,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

static int packet_bind_to_index(packet_endpoint*endpoint,int ifindex){
	net_device*dev=NULL;
	if(ifindex<0)RET(EINVAL);
	if(ifindex&&!(dev=netdev_get_by_index((uint32_t)ifindex)))
		return errno?:ENODEV;
	if(dev)netdev_put(dev);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){spinlock_unlock(&endpoint->lock);RET(EBADF);}
	endpoint->ifindex=(uint32_t)ifindex;
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static bool packet_membership_equal(
	const struct packet_mreq*first,const struct packet_mreq*second
){
	return first->mr_ifindex==second->mr_ifindex&&first->mr_type==second->mr_type&&
		first->mr_alen==second->mr_alen&&
		!memcmp(first->mr_address,second->mr_address,first->mr_alen);
}

static int packet_membership_change(
	packet_endpoint*endpoint,const socket_buffer*value,bool add
){
	struct packet_mreq request;
	packet_membership**at,*membership=NULL;
	net_device*dev;
	net_device_info info;
	uint32_t flag;
	int r=0;
	if(value->length<sizeof(request))RET(EINVAL);
	if(socket_buffer_read(value,0,&request,sizeof(request))!=0)RET(EFAULT);
	if(request.mr_ifindex<=0||request.mr_alen>sizeof(request.mr_address))RET(EINVAL);
	if(request.mr_type>PACKET_MR_UNICAST)RET(EINVAL);
	if(add&&!(membership=zalloc(sizeof(*membership))))RET(ENOMEM);
	if(!(dev=netdev_get_by_index((uint32_t)request.mr_ifindex))){
		free(membership);
		return errno?:ENODEV;
	}
	if(netdev_get_info(dev,&info)!=0){r=errno?:ENODEV;goto fail;}
	if(request.mr_type==PACKET_MR_MULTICAST||
	   request.mr_type==PACKET_MR_UNICAST){
		if(!request.mr_alen||request.mr_alen!=info.addr_len){r=EINVAL;goto fail;}
		if((request.mr_type==PACKET_MR_MULTICAST)!=
		   ((request.mr_address[0]&1)!=0)){r=EINVAL;goto fail;}
	}
	flag=packet_membership_flag(request.mr_type);
	if((r=mutex_lock(&endpoint->control_lock))!=0)goto fail;
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	spinlock_unlock(&endpoint->lock);
	if(r)goto unlock;
	for(at=&endpoint->memberships;*at;at=&(*at)->next)
		if(packet_membership_equal(&(*at)->request,&request))break;
	if(add){
		if(*at){r=EADDRINUSE;goto unlock;}
		if((r=netdev_change_rx_mode(dev,flag,1))!=0)goto unlock;
		membership->request=request;
		membership->next=endpoint->memberships;
		endpoint->memberships=membership;
		membership=NULL;
	}else{
		if(!*at){r=EADDRNOTAVAIL;goto unlock;}
		if((r=netdev_change_rx_mode(dev,flag,-1))!=0)goto unlock;
		membership=*at;
		*at=membership->next;
	}
	unlock:
	mutex_unlock(&endpoint->control_lock);
	fail:
	netdev_put(dev);
	free(membership);
	return r?SETERR(r):0;
}

static int packet_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	net_device*dev;
	char name[IFNAMSIZ];
	int number,r;
	if(!endpoint||!value)RET(EINVAL);
	if(level==SOL_SOCKET){
		if(option==SO_BINDTOIFINDEX){
			CHKRET(packet_option_read_int(value,&number));
			return packet_bind_to_index(endpoint,number);
		}
		if(option!=SO_BINDTODEVICE)RET(ENOPROTOOPT);
		if(value->length>=sizeof(name))RET(ENODEV);
		memzero(name,sizeof(name));
		if(value->length&&socket_buffer_read(value,0,name,value->length)!=0)
			RET(EFAULT);
		if(!name[0])return packet_bind_to_index(endpoint,0);
		if(!(dev=netdev_get_by_name(name)))return errno?:ENODEV;
		number=(int)dev->ifindex;
		netdev_put(dev);
		return packet_bind_to_index(endpoint,number);
	}
	if(level!=SOL_PACKET)RET(ENOPROTOOPT);
	if(option==PACKET_ADD_MEMBERSHIP||option==PACKET_DROP_MEMBERSHIP)
		return packet_membership_change(
			endpoint,value,option==PACKET_ADD_MEMBERSHIP
		);
	switch(option){
		case PACKET_RECV_OUTPUT:
		case PACKET_RX_RING:
		case PACKET_TX_RING:
		case PACKET_VNET_HDR:
		case PACKET_VNET_HDR_SZ:
		case PACKET_TX_TIMESTAMP:
		case PACKET_TIMESTAMP:
		case PACKET_FANOUT:
		case PACKET_FANOUT_DATA:
		case PACKET_TX_HAS_OFF:
		case PACKET_ROLLOVER_STATS:
			RET(EOPNOTSUPP);
		default:break;
	}
	if((option==PACKET_COPY_THRESH||option==PACKET_VERSION||
	    option==PACKET_RESERVE||option==PACKET_LOSS||
	    option==PACKET_IGNORE_OUTGOING||option==PACKET_QDISC_BYPASS)&&
	   value->length!=sizeof(int))RET(EINVAL);
	CHKRET(packet_option_read_int(value,&number));
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else switch(option){
		case PACKET_AUXDATA:endpoint->auxdata=number!=0;r=0;break;
		case PACKET_ORIGDEV:endpoint->origdev=number!=0;r=0;break;
		case PACKET_COPY_THRESH:
			if(number<0)r=EINVAL;
			else endpoint->copy_threshold=(uint32_t)number,r=0;
			break;
		case PACKET_VERSION:
			if(number<TPACKET_V1||number>TPACKET_V3)r=EINVAL;
			else endpoint->version=(uint8_t)number,r=0;
			break;
		case PACKET_RESERVE:
			if(number<0)r=EINVAL;
			else endpoint->reserve=(uint32_t)number,r=0;
			break;
		case PACKET_LOSS:endpoint->loss=number!=0;r=0;break;
		case PACKET_IGNORE_OUTGOING:
			if(number<0||number>1)r=EINVAL;
			else endpoint->ignore_outgoing=number!=0,r=0;
			break;
		case PACKET_QDISC_BYPASS:endpoint->qdisc_bypass=number!=0;r=0;break;
		default:r=ENOPROTOOPT;break;
	}
	spinlock_unlock(&endpoint->lock);
	return r?SETERR(r):0;
}

static int packet_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	struct tpacket_stats_v3 stats3={0};
	struct tpacket_stats stats={0};
	uint8_t version;
	int number,r=0;
	if(!endpoint||!value||!length)RET(EINVAL);
	if(level==SOL_SOCKET&&option==SO_BINDTOIFINDEX){
		spinlock_lock(&endpoint->lock);
		number=(int)endpoint->ifindex;
		spinlock_unlock(&endpoint->lock);
		return packet_option_write(value,length,&number,sizeof(number));
	}
	if(level!=SOL_PACKET)RET(ENOPROTOOPT);
	if(option==PACKET_HDRLEN){
		CHKRET(packet_option_read_int(value,&number));
		switch(number){
			case TPACKET_V1:number=sizeof(struct tpacket_hdr);break;
			case TPACKET_V2:number=sizeof(struct tpacket2_hdr);break;
			case TPACKET_V3:number=sizeof(struct tpacket3_hdr);break;
			default:RET(EINVAL);
		}
		return packet_option_write(value,length,&number,sizeof(number));
	}
	spinlock_lock(&endpoint->lock);
	version=endpoint->version;
	if(endpoint->closed)r=EBADF;
	else switch(option){
		case PACKET_STATISTICS:
			if(endpoint->version==TPACKET_V3){
				stats3.tp_packets=endpoint->packets;
				stats3.tp_drops=endpoint->drops;
			}else{
				stats.tp_packets=endpoint->packets;
				stats.tp_drops=endpoint->drops;
			}
			endpoint->packets=endpoint->drops=0;
			break;
		case PACKET_AUXDATA:number=endpoint->auxdata;break;
		case PACKET_ORIGDEV:number=endpoint->origdev;break;
		case PACKET_COPY_THRESH:number=(int)endpoint->copy_threshold;break;
		case PACKET_VERSION:number=endpoint->version;break;
		case PACKET_RESERVE:number=(int)endpoint->reserve;break;
		case PACKET_LOSS:number=endpoint->loss;break;
		case PACKET_IGNORE_OUTGOING:number=endpoint->ignore_outgoing;break;
		case PACKET_QDISC_BYPASS:number=endpoint->qdisc_bypass;break;
		default:r=ENOPROTOOPT;break;
	}
	spinlock_unlock(&endpoint->lock);
	if(r)return SETERR(r);
	if(option==PACKET_STATISTICS){
		if(version==TPACKET_V3)
			return packet_option_write(value,length,&stats3,sizeof(stats3));
		return packet_option_write(value,length,&stats,sizeof(stats));
	}
	return packet_option_write(value,length,&number,sizeof(number));
}

static const socket_operations packet_operations={
	.release=packet_release,
	.bind=packet_bind,
	.getname=packet_getname,
	.sendmsg=packet_sendmsg,
	.recvmsg=packet_recvmsg,
	.setsockopt=packet_setsockopt,
	.getsockopt=packet_getsockopt,
	.poll=packet_poll,
};

static int packet_create(socket*sock,int protocol){
	packet_endpoint*endpoint;
	if(!sock)RET(EINVAL);
	if(sock->type!=SOCK_DGRAM&&sock->type!=SOCK_RAW)RET(ESOCKTNOSUPPORT);
	if(!(endpoint=packet_endpoint_new(
		(uint8_t)sock->type,ntohs((uint16_t)protocol)
	)))return errno?:ENOMEM;
	sock->private=endpoint;
	sock->ops=&packet_operations;
	return 0;
}

static socket_family packet_family={
	.family=AF_PACKET,
	.create=packet_create,
};
REGISTER_SOCKET_FAMILY(packet_family);

static void packet_init(void){
	int r=net_packet_handler_register(&packet_handler);
	if(r&&r!=EEXIST)
		log_warn("register packet socket handler failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(packet_init);

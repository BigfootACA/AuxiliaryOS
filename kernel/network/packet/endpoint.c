/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * AF_PACKET endpoint registry and receive queue.
 */

#define TAG "packet-endpoint"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/core/kernel.h>
#include<kernel/net/netdevice.h>
#include<kernel/mm/memory.h>
#include "packet.h"

static spinlock packet_lock=spinlock_initiator;
static packet_endpoint*packet_endpoints;
static size_t packet_endpoint_count;

uint32_t packet_membership_flag(unsigned short type){
	if(type==PACKET_MR_PROMISC)return NETDEV_F_PROMISC;
	if(type==PACKET_MR_MULTICAST)return NETDEV_F_ALLMULTI;
	if(type==PACKET_MR_ALLMULTI)return NETDEV_F_ALLMULTI;
	return 0;
}

size_t packet_record_size(size_t length){
	if(length>SIZE_MAX-sizeof(packet_record)-PACKET_RECORD_ALIGN)
		return SIZE_MAX;
	return (sizeof(packet_record)+length+PACKET_RECORD_ALIGN)&~PACKET_RECORD_ALIGN;
}

void packet_ring_copy_out(const packet_endpoint*endpoint,size_t offset,void*out,size_t length){
	size_t first=MIN(length,PACKET_SOCKET_BUFFER-offset);
	if(first)memcpy(out,endpoint->receive_buffer+offset,first);
	if(length>first)memcpy((uint8_t*)out+first,endpoint->receive_buffer,length-first);
}

static void packet_ring_copy_in(packet_endpoint*endpoint,const void*data,size_t length){
	size_t first=MIN(length,PACKET_SOCKET_BUFFER-endpoint->receive_tail);
	if(first)memcpy(endpoint->receive_buffer+endpoint->receive_tail,data,first);
	if(length>first)memcpy(endpoint->receive_buffer,(const uint8_t*)data+first,length-first);
	endpoint->receive_tail=(endpoint->receive_tail+length)%PACKET_SOCKET_BUFFER;
}

packet_endpoint*packet_endpoint_get(packet_endpoint*endpoint){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

void packet_endpoint_put(packet_endpoint*endpoint){
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	WARN_ON(endpoint->bound_dev||endpoint->memberships);
	kvfree(endpoint->receive_buffer);
	free(endpoint);
}

packet_endpoint*packet_endpoint_new(socket*owner,uint8_t type,uint16_t protocol){
	packet_endpoint*endpoint=zalloc(sizeof(*endpoint));
	if(!endpoint)return NULL;
	endpoint->receive_buffer=kvmalloc(PACKET_SOCKET_BUFFER);
	if(!endpoint->receive_buffer){
		free(endpoint);
		return NULL;
	}
	atomic_set(&endpoint->refs,1);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->receive_lock,"packet-receive");
	mutex_init(&endpoint->control_lock,"packet-control");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("packet-read");
	endpoint->owner=owner;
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

void packet_endpoint_remove(packet_endpoint*endpoint){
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

static void packet_netdev_unregister(net_device*dev){
	packet_endpoint*selected[PACKET_SOCKET_MAX],*endpoint;
	size_t count=0;
	if(unlikely(!dev))return;
	spinlock_lock(&packet_lock);
	for(endpoint=packet_endpoints;endpoint&&count<ARRAY_SIZE(selected);endpoint=endpoint->next)
		selected[count++]=packet_endpoint_get(endpoint);
	spinlock_unlock(&packet_lock);
	for(size_t i=0;i<count;i++){
		packet_membership*detached=NULL,*membership;
		packet_membership**at;
		net_device*bound=NULL;
		endpoint=selected[i];
		spinlock_lock(&endpoint->lock);
		if(endpoint->bound_dev==dev){
			bound=endpoint->bound_dev;
			endpoint->bound_dev=NULL;
			endpoint->ifindex=UINT32_MAX;
		}
		for(at=&endpoint->memberships;*at;){
			membership=*at;
			if(membership->dev!=dev){
				at=&membership->next;
				continue;
			}
			*at=membership->next;
			membership->next=detached;
			detached=membership;
		}
		spinlock_unlock(&endpoint->lock);
		if(bound)netdev_put(bound);
		while((membership=detached)){
			detached=membership->next;
			netdev_put(membership->dev);
			free(membership);
		}
		packet_endpoint_put(endpoint);
	}
}

static netdev_unregister_notifier packet_netdev_notifier={
	.notify=packet_netdev_unregister,
};

int packet_endpoint_register_notifier(void){
	return netdev_register_unregister_notifier(&packet_netdev_notifier);
}

#define PACKET_BPF_MEM 16U

static bool packet_bpf_read(const packet_endpoint*endpoint,
	const void*link_header,size_t link_length,const void*payload,
	size_t payload_length,uint64_t offset,size_t size,uint32_t*out){
	const uint8_t*first,*second=NULL;
	size_t first_length,total;
	uint32_t value=0;
	if(endpoint->type==SOCK_DGRAM){
		first=payload;
		first_length=payload_length;
		total=payload_length;
	}else{
		first=link_header;
		first_length=link_length;
		second=payload;
		if(link_length>SIZE_MAX-payload_length)return false;
		total=link_length+payload_length;
	}
	if(offset>total||size>total-(size_t)offset)return false;
	for(size_t i=0;i<size;i++){
		size_t at=(size_t)offset+i;
		uint8_t byte;
		if(at<first_length){
			if(!first)return false;
			byte=first[at];
		}else{
			if(!second)return false;
			byte=second[at-first_length];
		}
		value=value<<8|byte;
	}
	*out=value;
	return true;
}

static bool packet_bpf_match(const packet_endpoint*endpoint,
	const void*link_header,size_t link_length,const void*payload,
	size_t payload_length){
	uint32_t a=0,x=0,mem[PACKET_BPF_MEM]={0};
	size_t length=endpoint->filter_len,total=payload_length,pc=0;
	const struct sock_filter*filter=endpoint->filter;
	if(endpoint->type!=SOCK_DGRAM&&link_length<=SIZE_MAX-payload_length)
		total=link_length+payload_length;
	for(size_t steps=0;steps<PACKET_FILTER_MAX*4&&pc<length;steps++){
		const struct sock_filter*ins=&filter[pc];
		uint16_t code=ins->code,op=code&0x07,mode=code&0xe0;
		uint32_t source=(code&BPF_X)?x:ins->k;
		size_t size=0;
		bool jump=false;
		switch(op){
			case BPF_LD:
				if(mode==BPF_IMM)a=ins->k;
				else if(mode==BPF_LEN)a=(uint32_t)MIN(total,UINT32_MAX);
				else if(mode==BPF_MEM){
					if(ins->k>=PACKET_BPF_MEM)return false;
					a=mem[ins->k];
				}else if(mode==BPF_ABS||mode==BPF_IND){
					uint64_t offset=mode==BPF_ABS?ins->k:
						(uint64_t)x+ins->k;
					size=(code&0x18)==BPF_W?4:
						(code&0x18)==BPF_H?2:1;
					if(!packet_bpf_read(endpoint,link_header,link_length,
					   payload,payload_length,offset,size,&a))return false;
				}else return false;
				break;
			case BPF_LDX:
				if(mode==BPF_IMM)x=ins->k;
				else if(mode==BPF_LEN)x=(uint32_t)MIN(total,UINT32_MAX);
				else if(mode==BPF_MEM){
					if(ins->k>=PACKET_BPF_MEM)return false;
					x=mem[ins->k];
				}else if(mode==BPF_MSH){
					if(!packet_bpf_read(endpoint,link_header,link_length,
					   payload,payload_length,ins->k,1,&x))return false;
					x=(x&15U)*4U;
				}else return false;
				break;
			case BPF_ST:
				if(ins->k>=PACKET_BPF_MEM)return false;
				mem[ins->k]=a;
				break;
			case BPF_STX:
				if(ins->k>=PACKET_BPF_MEM)return false;
				mem[ins->k]=x;
				break;
			case BPF_ALU:
				switch(code&0xf0){
					case BPF_ADD:a+=source;break;
					case BPF_SUB:a-=source;break;
					case BPF_MUL:a*=source;break;
					case BPF_DIV:if(!source)return false;a/=source;break;
					case BPF_OR:a|=source;break;
					case BPF_AND:a&=source;break;
					case BPF_LSH:a=source>=32?0:a<<source;break;
					case BPF_RSH:a=source>=32?0:a>>source;break;
					case BPF_NEG:a=0U-a;break;
					case BPF_MOD:if(!source)return false;a%=source;break;
					case BPF_XOR:a^=source;break;
					default:return false;
				}
				break;
			case BPF_JMP:
				switch(code&0xf0){
					case BPF_JA:
						pc+=(size_t)ins->k+1;
						break;
					case BPF_JEQ:
						pc+=(size_t)(a==source?ins->jt:ins->jf)+1;
						break;
					case BPF_JGT:
						pc+=(size_t)(a>source?ins->jt:ins->jf)+1;
						break;
					case BPF_JGE:
						pc+=(size_t)(a>=source?ins->jt:ins->jf)+1;
						break;
					case BPF_JSET:
						pc+=(size_t)((a&source)!=0?ins->jt:ins->jf)+1;
						break;
					default:return false;
				}
				jump=true;
				break;
			case BPF_RET:
				if(code==(BPF_RET|BPF_A))return a!=0;
				if(code==(BPF_RET|BPF_K))return ins->k!=0;
				return false;
			case BPF_MISC:
				if(code==(BPF_MISC|BPF_TAX))x=a;
				else if(code==(BPF_MISC|BPF_TXA))a=x;
				else return false;
				break;
			default:return false;
		}
		if(!jump)pc++;
	}
	return false;
}

static int packet_enqueue(
	packet_endpoint*endpoint,const struct sockaddr_ll*address,
	const void*link_header,size_t link_length,
	const void*payload,size_t payload_length,const net_packet_info*info
){
	packet_record record={
		.address=*address,
		.checksum_state=info?info->offload.checksum_state:NETDEV_CHECKSUM_NONE,
	};
	size_t length,total,padding;
	bool too_large;
	if(endpoint->type==SOCK_DGRAM)link_length=0;
	too_large=link_length>PACKET_SOCKET_BUFFER-sizeof(packet_record)-PACKET_RECORD_ALIGN;
	if(!too_large)
		too_large=payload_length>PACKET_SOCKET_BUFFER-sizeof(packet_record)-PACKET_RECORD_ALIGN-link_length;
	if(too_large)RET(EMSGSIZE);
	if((link_length&&!link_header)||(!payload&&payload_length))RET(EINVAL);
	length=link_length+payload_length;
	total=packet_record_size(length);
	if(total>PACKET_SOCKET_BUFFER)RET(EMSGSIZE);
	record.length=(uint32_t)length;
	record.network_offset=(uint16_t)MIN(link_length,(size_t)UINT16_MAX);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		RET(EBADF);
	}
	if(endpoint->filter_len&&!packet_bpf_match(endpoint,link_header,
	   link_length,payload,payload_length)){
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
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
	packet_endpoint*endpoint,net_device*dev,uint32_t ifindex,
	uint16_t protocol,bool outgoing
){
	uint32_t bound=0;
	if(endpoint->owner)bound=__atomic_load_n(&endpoint->owner->bound_ifindex,__ATOMIC_ACQUIRE);
	return !endpoint->closed&&endpoint->protocol!=0&&
		(endpoint->protocol==ETH_P_ALL||endpoint->protocol==protocol)&&
		(!endpoint->bound_dev||endpoint->bound_dev==dev)&&
		(!endpoint->ifindex||endpoint->ifindex==ifindex)&&
		(!bound||bound==ifindex)&&(!outgoing||!endpoint->ignore_outgoing);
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
		address.sll_halen=(unsigned char)MIN(packet_info->source_address_length,sizeof(address.sll_addr));
		if(address.sll_halen&&packet_info->source_address)
			memcpy(address.sll_addr,packet_info->source_address,address.sll_halen);
		link_header=packet_info->link_header;
		link_length=packet_info->link_header_length;
	}
	spinlock_lock(&packet_lock);
	for(endpoint=packet_endpoints;endpoint;endpoint=endpoint->next)
		selected[count++]=packet_endpoint_get(endpoint);
	spinlock_unlock(&packet_lock);
	for(size_t i=0;i<count;i++){
		bool selected_match;
		endpoint=selected[i];
		spinlock_lock(&endpoint->lock);
		selected_match=packet_endpoint_matches(
			endpoint,dev,device_info.ifindex,protocol,outgoing
		);
		spinlock_unlock(&endpoint->lock);
		if(selected_match){
			matched=true;
			if(packet_enqueue(endpoint,&address,link_header,link_length,data,length,
				packet_info)==0)
				delivered=true;
		}
		packet_endpoint_put(endpoint);
	}
	return delivered||matched?0:ENOPROTOOPT;
}

static net_packet_handler packet_handler={
	.protocol=NET_PROTOCOL_ALL,
	.receive=packet_receive,
	.receive_outgoing=true,
};

int packet_receive_register(void){
	return net_packet_handler_register(&packet_handler);
}

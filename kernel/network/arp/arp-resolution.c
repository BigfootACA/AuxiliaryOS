/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv4 ARP packet resolution, retry, and receive handling.
 */

#define TAG "arp-resolution"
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
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include "arp.h"

#define ARP_REQUEST_RETRIES 3U
#define ARP_REQUEST_WAIT_MS 100U
#define ARP_RESOLUTION_MAX 64U
#define ARP_PENDING_PER_NEIGHBOR 16U
#define ARP_PENDING_TOTAL_MAX 256U

typedef struct arp_pending_packet arp_pending_packet;
typedef struct arp_resolution arp_resolution;

struct arp_pending_packet{
	arp_pending_packet*next;
	uint8_t*packet;
	size_t length;
};

struct arp_resolution{
	arp_resolution*next;
	net_device*dev;
	uint32_t source;
	uint32_t address;
	arp_pending_packet*head;
	arp_pending_packet*tail;
	size_t count;
	unsigned retries;
};

typedef struct arp_packet{
	uint16_t hardware_type;
	uint16_t protocol_type;
	uint8_t hardware_length;
	uint8_t protocol_length;
	uint16_t operation;
	uint8_t sender_hardware[ETH_ALEN];
	uint32_t sender_protocol;
	uint8_t target_hardware[ETH_ALEN];
	uint32_t target_protocol;
}__attribute__((packed))arp_packet;

static spinlock arp_pending_lock=spinlock_initiator;
static arp_resolution*arp_resolutions;
static size_t arp_resolution_count;
static size_t arp_pending_count;
static void arp_retry(work_struct*work);
// runs every ARP_REQUEST_WAIT_MS while a resolution is pending, and not otherwise
static DECLARE_DELAYED_WORK(arp_retry_work,arp_retry);

static bool arp_protocol_address_valid(uint32_t address){
	return address&&address!=htonl(INADDR_BROADCAST)&&
		!IN_MULTICAST(ntohl(address));
}

static int arp_send_request(net_device*dev,uint32_t source,uint32_t target){
	static const uint8_t broadcast[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xff,
	};
	arp_packet packet;
	net_device_info info;
	uint32_t selected=source;
	int r;
	if(unlikely(!dev||!target))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))RET(EAFNOSUPPORT);
	if(unlikely(info.flags&NETDEV_F_NOARP))RET(EOPNOTSUPP);
	if(!selected){
		ipv4_address_info address;
		if(ipv4_address_get(dev,&address)==0)selected=address.address;
	}
	memzero(&packet,sizeof(packet));
	packet.hardware_type=htons(ARPHRD_ETHER);
	packet.protocol_type=htons(ETH_P_IP);
	packet.hardware_length=ETH_ALEN;
	packet.protocol_length=sizeof(uint32_t);
	packet.operation=htons(ARPOP_REQUEST);
	memcpy(packet.sender_hardware,info.dev_addr,ETH_ALEN);
	packet.sender_protocol=selected;
	packet.target_protocol=target;
	r=ethernet_xmit(dev,broadcast,ETH_P_ARP,&packet,sizeof(packet));
	if(r)return SETERR(r);
	return 0;
}

static void arp_pending_packet_free(arp_pending_packet*pending){
	if(!pending)return;
	free(pending->packet);
	free(pending);
}

static void arp_resolution_free(arp_resolution*resolution){
	arp_pending_packet*pending;
	if(!resolution)return;
	while(resolution->head){
		pending=resolution->head;
		resolution->head=pending->next;
		arp_pending_packet_free(pending);
	}
	netdev_put(resolution->dev);
	free(resolution);
}

static arp_resolution*arp_resolution_find_locked(net_device*dev,uint32_t address){
	arp_resolution*resolution;
	for(resolution=arp_resolutions;resolution;resolution=resolution->next)
		if(resolution->dev==dev&&resolution->address==address)return resolution;
	return NULL;
}

static void arp_resolution_xmit(arp_resolution*resolution,const uint8_t hardware[ETH_ALEN]){
	arp_pending_packet*pending;
	while(resolution&&resolution->head){
		pending=resolution->head;
		resolution->head=pending->next;
		(void)ethernet_xmit(resolution->dev,hardware,ETH_P_IP,pending->packet,pending->length);
		arp_pending_packet_free(pending);
	}
	if(resolution){
		resolution->tail=NULL;
		resolution->count=0;
	}
}

void arp_pending_flush(net_device*dev,uint32_t address){
	arp_resolution**at,*ready=NULL,*resolution;
	uint8_t hardware[ETH_ALEN];
	if(!dev)return;
	spinlock_lock(&arp_pending_lock);
	/* Keep ARP cache access ordered after pending state access. */
	if(arp_cache_lookup(dev,address,hardware,NULL)!=0){
		spinlock_unlock(&arp_pending_lock);
		return;
	}
	for(at=&arp_resolutions;*at;){
		if((*at)->dev!=dev||(address&&(*at)->address!=address)){
			at=&(*at)->next;
			continue;
		}
		resolution=*at;
		*at=resolution->next;
		resolution->next=ready;
		ready=resolution;
		arp_resolution_count--;
		arp_pending_count-=resolution->count;
	}
	spinlock_unlock(&arp_pending_lock);
	while(ready){
		resolution=ready;
		ready=ready->next;
		arp_resolution_xmit(resolution,hardware);
		arp_resolution_free(resolution);
	}
}

void arp_pending_discard_device(net_device*dev){
	arp_resolution**at,*discarded=NULL,*resolution;
	if(!dev)return;
	spinlock_lock(&arp_pending_lock);
	for(at=&arp_resolutions;*at;){
		if((*at)->dev!=dev){
			at=&(*at)->next;
			continue;
		}
		resolution=*at;
		*at=resolution->next;
		resolution->next=discarded;
		discarded=resolution;
		arp_resolution_count--;
		arp_pending_count-=resolution->count;
	}
	spinlock_unlock(&arp_pending_lock);
	while(discarded){
		resolution=discarded;
		discarded=discarded->next;
		arp_resolution_free(resolution);
	}
}

int ipv4_arp_queue_packet(net_device*dev,uint32_t source,uint32_t address,const void*packet,size_t length){
	arp_pending_packet*pending;
	arp_resolution*resolution,*allocated;
	uint8_t hardware[ETH_ALEN];
	bool first=false,full;
	if(unlikely(!dev||!address||!packet||!length))RET(EINVAL);
	if(unlikely(length>UINT16_MAX))RET(EMSGSIZE);
	if(arp_cache_lookup(dev,address,hardware,NULL)==0)RET(EALREADY);
	pending=zalloc(sizeof(*pending));
	if(unlikely(!pending))RET(ENOMEM);
	pending->packet=malloc(length);
	if(unlikely(!pending->packet)){
		free(pending);
		RET(ENOMEM);
	}
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated)){
		arp_pending_packet_free(pending);
		RET(ENOMEM);
	}
	allocated->dev=netdev_get(dev);
	if(unlikely(!allocated->dev)){
		free(allocated);
		arp_pending_packet_free(pending);
		RET(ENODEV);
	}
	memcpy(pending->packet,packet,length);
	pending->length=length;
	spinlock_lock(&arp_pending_lock);
	resolution=arp_resolution_find_locked(dev,address);
	full=(resolution&&resolution->count>=ARP_PENDING_PER_NEIGHBOR)||arp_pending_count>=ARP_PENDING_TOTAL_MAX;
	if(!resolution&&arp_resolution_count>=ARP_RESOLUTION_MAX)full=true;
	if(full){
		spinlock_unlock(&arp_pending_lock);
		arp_resolution_free(allocated);
		arp_pending_packet_free(pending);
		RET(ENOBUFS);
	}
	if(!resolution){
		resolution=allocated;
		allocated=NULL;
		resolution->source=source;
		resolution->address=address;
		resolution->retries=1;
		resolution->next=arp_resolutions;
		arp_resolutions=resolution;
		arp_resolution_count++;
		first=true;
	}
	if(resolution->tail)resolution->tail->next=pending;
	else resolution->head=pending;
	resolution->tail=pending;
	resolution->count++;
	arp_pending_count++;
	spinlock_unlock(&arp_pending_lock);
	arp_resolution_free(allocated);
	if(arp_cache_lookup(dev,address,hardware,NULL)==0)arp_pending_flush(dev,address);
	else if(first){
		(void)arp_send_request(dev,source,address);
		// asked again, or given up on, from now on until it is answered
		(void)schedule_delayed_work(&arp_retry_work,ARP_REQUEST_WAIT_MS);
	}
	return 0;
}

/*
 * Each pending resolution answered by now sends what waited for it, one
 * asked often enough is given up on, and each other one is asked again;
 * then the same once more in a while, while any is left.
 */
static void arp_retry(work_struct*work){
	// a work item runs once at a time, so these need not be on the stack
	static struct arp_retry_request{
		net_device*dev;
		uint32_t source;
		uint32_t address;
	}requests[ARP_RESOLUTION_MAX];
	arp_resolution*resolution,*completed=NULL,*expired=NULL;
	size_t count=0;
	bool more;
	(void)work;
	spinlock_lock(&arp_pending_lock);
	for(arp_resolution**at=&arp_resolutions;*at;){
		uint8_t hardware[ETH_ALEN];
		resolution=*at;
		if(arp_cache_lookup(resolution->dev,resolution->address,hardware,NULL)==0){
			*at=resolution->next;
			resolution->next=completed;
			completed=resolution;
			arp_resolution_count--;
			arp_pending_count-=resolution->count;
			continue;
		}
		if(resolution->retries>=ARP_REQUEST_RETRIES){
			*at=resolution->next;
			resolution->next=expired;
			expired=resolution;
			arp_resolution_count--;
			arp_pending_count-=resolution->count;
			continue;
		}
		resolution->retries++;
		if(count<ARRAY_SIZE(requests)){
			requests[count].dev=netdev_get(resolution->dev);
			requests[count].source=resolution->source;
			requests[count].address=resolution->address;
			if(requests[count].dev)count++;
		}
		at=&resolution->next;
	}
	more=arp_resolutions!=NULL;
	spinlock_unlock(&arp_pending_lock);
	while(completed){
		uint8_t hardware[ETH_ALEN];
		resolution=completed;
		completed=completed->next;
		if(arp_cache_lookup(resolution->dev,resolution->address,hardware,NULL)==0)
			arp_resolution_xmit(resolution,hardware);
		arp_resolution_free(resolution);
	}
	while(expired){
		resolution=expired;
		expired=expired->next;
		arp_resolution_free(resolution);
	}
	for(size_t i=0;i<count;i++){
		(void)arp_send_request(requests[i].dev,requests[i].source,requests[i].address);
		netdev_put(requests[i].dev);
	}
	if(more)(void)schedule_delayed_work(&arp_retry_work,ARP_REQUEST_WAIT_MS);
}

int ipv4_arp_resolve(net_device*dev,uint32_t source,uint32_t address,uint8_t hardware[ETH_ALEN],bool nonblock){
	net_device_info info;
	int r;
	if(unlikely(!dev||!address||!hardware))RET(EINVAL);
	r=arp_cache_lookup(dev,address,hardware,NULL);
	if(!r)return 0;
	if(r!=ENOENT)return r;
	CHKRET(netdev_get_info(dev,&info));
	if(info.flags&NETDEV_F_NOARP)RET(EHOSTUNREACH);
	if(nonblock)RET(EAGAIN);
	for(unsigned retry=0;retry<ARP_REQUEST_RETRIES;retry++){
		CHKRET(arp_send_request(dev,source,address));
		for(unsigned wait=0;wait<ARP_REQUEST_WAIT_MS/10;wait++){
			task_msleep(10);
			if(arp_cache_lookup(dev,address,hardware,NULL)==0)return 0;
		}
	}
	RET(ETIMEDOUT);
}

static int arp_packet_receive(
	net_device*dev,uint16_t protocol,const void*data,size_t length,
	const net_packet_info*packet_info,void*private
){
	const arp_packet*packet=data;
	net_device_info info;
	arp_packet reply;
	uint16_t operation;
	bool header_valid,target_local,learned=false;
	int r;
	(void)protocol;
	(void)private;
	if(unlikely(!dev||!data||length<sizeof(*packet)))RET(EINVAL);
	if(unlikely((r=netdev_get_info(dev,&info))!=0))return r;
	if(packet_info&&(packet_info->outgoing||packet_info->packet_type==PACKET_OTHERHOST))return ENOPROTOOPT;
	if(info.flags&NETDEV_F_NOARP)return ENOPROTOOPT;
	header_valid=ntohs(packet->hardware_type)==ARPHRD_ETHER&&ntohs(packet->protocol_type)==ETH_P_IP;
	header_valid=header_valid&&packet->hardware_length==ETH_ALEN&&packet->protocol_length==sizeof(uint32_t);
	if(unlikely(!header_valid))RET(EPROTO);
	operation=ntohs(packet->operation);
	if(unlikely(operation!=ARPOP_REQUEST&&operation!=ARPOP_REPLY))RET(EPROTO);
	if(unlikely(!ethernet_address_valid(packet->sender_hardware)))RET(EPROTO);
	if(
		packet->sender_protocol&&
		!arp_protocol_address_valid(packet->sender_protocol)
	)return ENOPROTOOPT;
	if(packet_info){
		if(packet_info->source_address_length!=ETH_ALEN||!packet_info->source_address)RET(EPROTO);
		if(memcmp(packet_info->source_address,packet->sender_hardware,ETH_ALEN))RET(EPROTO);
	}
	target_local=ipv4_address_on_device(dev,packet->target_protocol);
	if(operation==ARPOP_REPLY&&(!target_local||memcmp(packet->target_hardware,info.dev_addr,ETH_ALEN)))return ENOPROTOOPT;
	if(target_local&&packet->sender_protocol&&!ipv4_address_on_device(dev,packet->sender_protocol))
		learned=arp_cache_learn(dev,packet->sender_protocol,packet->sender_hardware);
	if(learned)arp_pending_flush(dev,packet->sender_protocol);
	if(operation!=ARPOP_REQUEST||!target_local)return 0;
	memzero(&reply,sizeof(reply));
	reply.hardware_type=htons(ARPHRD_ETHER);
	reply.protocol_type=htons(ETH_P_IP);
	reply.hardware_length=ETH_ALEN;
	reply.protocol_length=sizeof(uint32_t);
	reply.operation=htons(ARPOP_REPLY);
	memcpy(reply.sender_hardware,info.dev_addr,ETH_ALEN);
	reply.sender_protocol=packet->target_protocol;
	memcpy(reply.target_hardware,packet->sender_hardware,ETH_ALEN);
	reply.target_protocol=packet->sender_protocol;
	r=ethernet_xmit(dev,packet->sender_hardware,ETH_P_ARP,&reply,sizeof(reply));
	if(r)return SETERR(r);
	return 0;
}

static net_packet_handler arp_packet_handler={
	.protocol=ETH_P_ARP,
	.receive=arp_packet_receive,
};

static void arp_packet_init(void){
	int r=net_packet_handler_register(&arp_packet_handler);
	if(r&&r!=EEXIST)log_warn("register ARP packet handler failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(arp_packet_init);

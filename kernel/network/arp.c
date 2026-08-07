/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Ethernet Address Resolution Protocol (ARP) for IPv4.
 */

#define TAG "arp"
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
#include<net/if_arp.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<kernel/ethernet.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/ipv4.h>
#include<kernel/log.h>
#include<kernel/netdevice.h>
#include<kernel/task.h>

#define ARP_REQUEST_RETRIES 3U
#define ARP_REQUEST_WAIT_MS 100U
#define ARP_PENDING_MAX 64U

typedef struct arp_entry arp_entry;
typedef struct arp_pending arp_pending;

struct arp_entry{
	arp_entry*next;
	net_device*dev;
	uint32_t address;
	uint8_t hardware[ETH_ALEN];
	uint16_t hardware_type;
	uint16_t flags;
};

struct arp_pending{
	arp_pending*next;
	net_device*dev;
	uint32_t source;
	uint32_t address;
	uint8_t*packet;
	size_t length;
	unsigned retries;
};

/* ARP is deliberately kept independent of the IPv4 route lock.  Receive
 * handlers can run from an interrupt path while route administration holds
 * the IPv4 configuration lock. */
static spinlock arp_lock=spinlock_initiator;
static arp_entry*arp_entries;
static size_t arp_entry_count;
static arp_pending*arp_pending_packets;
static size_t arp_pending_count;
static wait_queue arp_pending_wait=wait_queue_initiator("arp-retry");
static task*arp_retry_task;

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

static void arp_pending_flush(net_device*dev,uint32_t address);
static void arp_pending_discard_device(net_device*dev);
static int arp_send_request(net_device*dev,uint32_t source,uint32_t target);

static arp_entry*arp_find_locked(net_device*dev,uint32_t address){
	arp_entry*entry;
	for(entry=arp_entries;entry;entry=entry->next)
		if(entry->dev==dev&&entry->address==address)return entry;
	return NULL;
}

/* Internal lookup used by packet output and the retry loop.  It deliberately
 * does not set errno: a missing neighbour is an expected state while ARP is
 * resolving and should not generate a diagnostic for every poll. */
static int arp_lookup_entry(
	net_device*dev,uint32_t address,uint8_t hardware[ETH_ALEN],uint16_t*flags
){
	arp_entry*entry;
	if(!dev||!address||!hardware)return EINVAL;
	spinlock_lock(&arp_lock);
	entry=arp_find_locked(dev,address);
	if(!entry||!has_bit(entry->flags,ATF_COM)){
		spinlock_unlock(&arp_lock);
		return ENOENT;
	}
	memcpy(hardware,entry->hardware,ETH_ALEN);
	if(flags)*flags=entry->flags;
	spinlock_unlock(&arp_lock);
	return 0;
}

static void arp_entry_free(arp_entry*entry){
	if(!entry)return;
	netdev_put(entry->dev);
	free(entry);
}

static bool arp_hardware_valid(const uint8_t hardware[ETH_ALEN]){
	return hardware&&ethernet_address_valid(hardware);
}

/* Learn a sender from an incoming frame.  A permanent entry keeps its
 * administrative flags, but its address is refreshed when the peer sends a
 * valid frame, matching Linux's normal neighbour-cache behaviour. */
static void arp_learn(
	net_device*dev,uint32_t address,const uint8_t hardware[ETH_ALEN]
){
	arp_entry*entry,*allocated=NULL,*evicted=NULL;
	if(!dev||!address||!arp_hardware_valid(hardware))return;
	spinlock_lock(&arp_lock);
	entry=arp_find_locked(dev,address);
	if(entry){
		memcpy(entry->hardware,hardware,ETH_ALEN);
		entry->flags|=ATF_COM;
		spinlock_unlock(&arp_lock);
		return;
	}
	spinlock_unlock(&arp_lock);
	if(!(allocated=zalloc(sizeof(*allocated))))return;
	allocated->dev=netdev_get(dev);
	if(!allocated->dev){free(allocated);return;}
	allocated->address=address;
	memcpy(allocated->hardware,hardware,ETH_ALEN);
	allocated->hardware_type=ARPHRD_ETHER;
	allocated->flags=ATF_COM;
	spinlock_lock(&arp_lock);
	/* A concurrent request may have installed the same peer while the
	 * allocation was in progress. */
	entry=arp_find_locked(dev,address);
	if(entry){
		memcpy(entry->hardware,hardware,ETH_ALEN);
		entry->flags|=ATF_COM;
		spinlock_unlock(&arp_lock);
		arp_entry_free(allocated);
		return;
	}
	if(arp_entry_count>=IPV4_ARP_MAX){
		arp_entry**at;
		for(at=&arp_entries;*at;at=&(*at)->next)
			if(!has_bit((*at)->flags,ATF_PERM))break;
		if(*at){
			evicted=*at;
			*at=evicted->next;
			arp_entry_count--;
		}
	}
	if(arp_entry_count<IPV4_ARP_MAX){
		allocated->next=arp_entries;
		arp_entries=allocated;
		arp_entry_count++;
		allocated=NULL;
	}
	spinlock_unlock(&arp_lock);
	arp_entry_free(evicted);
	arp_entry_free(allocated);
}

static void arp_info_fill(const arp_entry*entry,ipv4_arp_info*info){
	net_device_info device;
	memzero(info,sizeof(*info));
	if(netdev_get_info(entry->dev,&device)==0){
		strlcpy(info->name,device.name,sizeof(info->name));
		info->ifindex=device.ifindex;
	}
	info->address=entry->address;
	memcpy(info->hardware,entry->hardware,ETH_ALEN);
	info->hardware_type=entry->hardware_type;
	info->flags=entry->flags;
}

int ipv4_arp_set(
	net_device*dev,uint32_t address,const uint8_t hardware[ETH_ALEN],
	uint16_t flags
){
	arp_entry*entry,*allocated=NULL;
	net_device_info info;
	if(unlikely(!dev||!address||!hardware))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))
		RET(EAFNOSUPPORT);
	if(unlikely(!arp_hardware_valid(hardware)))RET(EINVAL);
	if(!(allocated=zalloc(sizeof(*allocated))))RET(ENOMEM);
	allocated->dev=netdev_get(dev);
	if(!allocated->dev){free(allocated);RET(ENODEV);}
	allocated->address=address;
	memcpy(allocated->hardware,hardware,ETH_ALEN);
	allocated->hardware_type=ARPHRD_ETHER;
	allocated->flags=flags|ATF_COM;
	spinlock_lock(&arp_lock);
	entry=arp_find_locked(dev,address);
	if(entry){
		memcpy(entry->hardware,hardware,ETH_ALEN);
		entry->hardware_type=ARPHRD_ETHER;
		entry->flags=flags|ATF_COM;
		spinlock_unlock(&arp_lock);
		arp_pending_flush(dev,address);
		arp_entry_free(allocated);
		return 0;
	}
	if(arp_entry_count>=IPV4_ARP_MAX){
		spinlock_unlock(&arp_lock);
		arp_entry_free(allocated);
		RET(ENOSPC);
	}
	allocated->next=arp_entries;
	arp_entries=allocated;
	arp_entry_count++;
	spinlock_unlock(&arp_lock);
	arp_pending_flush(dev,address);
	return 0;
}

int ipv4_arp_delete(net_device*dev,uint32_t address){
	arp_entry**at,*entry;
	if(unlikely(!dev||!address))RET(EINVAL);
	spinlock_lock(&arp_lock);
	for(at=&arp_entries;*at;at=&(*at)->next)
		if((*at)->dev==dev&&(*at)->address==address)break;
	if(!*at){spinlock_unlock(&arp_lock);RET(ENOENT);}
	entry=*at;
	*at=entry->next;
	arp_entry_count--;
	spinlock_unlock(&arp_lock);
	arp_entry_free(entry);
	return 0;
}

int ipv4_arp_lookup(
	net_device*dev,uint32_t address,uint8_t hardware[ETH_ALEN],uint16_t*flags
){
	if(unlikely(!dev||!address||!hardware))RET(EINVAL);
	if(arp_lookup_entry(dev,address,hardware,flags)!=0)RET(ENOENT);
	return 0;
}

int ipv4_arp_snapshot(
	ipv4_arp_info*out,size_t capacity,size_t*written,size_t*total
){
	arp_entry*entry;
	size_t used=0,count=0;
	if(unlikely(capacity&&!out))RET(EINVAL);
	spinlock_lock(&arp_lock);
	for(entry=arp_entries;entry;entry=entry->next){
		if(used<capacity)arp_info_fill(entry,&out[used++]);
		count++;
	}
	spinlock_unlock(&arp_lock);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

void ipv4_arp_flush_device(net_device*dev){
	arp_entry**at,*entry,*removed=NULL;
	if(!dev)return;
	spinlock_lock(&arp_lock);
	for(at=&arp_entries;*at;){
		if((*at)->dev!=dev){at=&(*at)->next;continue;}
		entry=*at,*at=entry->next;
		entry->next=removed,removed=entry;
		arp_entry_count--;
	}
	spinlock_unlock(&arp_lock);
	while(removed){
		entry=removed,removed=entry->next;
		arp_entry_free(entry);
	}
	arp_pending_discard_device(dev);
}

static int arp_send_request(
	net_device*dev,uint32_t source,uint32_t target
){
	static const uint8_t broadcast[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xff,
	};
	arp_packet packet;
	net_device_info info;
	uint32_t selected=source;
	int r;
	if(unlikely(!dev||!target))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))
		RET(EAFNOSUPPORT);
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
	return r?SETERR(r):0;
}

static void arp_pending_free(arp_pending*pending){
	if(!pending)return;
	netdev_put(pending->dev);
	free(pending->packet);
	free(pending);
}

/*
 * Move packets waiting for a neighbour out of the ARP lock before handing
 * them to the network driver.  RX processing is allowed to transmit the
 * completed packet, but must not hold arp_lock while doing so.
 */
static void arp_pending_flush(net_device*dev,uint32_t address){
	arp_pending**at,*pending,*ready=NULL;
	uint8_t hardware[ETH_ALEN];
	if(!dev)return;
	spinlock_lock(&arp_lock);
	for(at=&arp_pending_packets;*at;){
		if((*at)->dev!=dev||
			(address&&(*at)->address!=address)){
			at=&(*at)->next;
			continue;
		}
		pending=*at,*at=pending->next;
		pending->next=ready,ready=pending;
		arp_pending_count--;
	}
	spinlock_unlock(&arp_lock);
	while(ready){
		pending=ready,ready=ready->next;
		if(!ipv4_arp_lookup(dev,pending->address,hardware,NULL))
			(void)ethernet_xmit(dev,hardware,ETH_P_IP,
				pending->packet,pending->length);
		arp_pending_free(pending);
	}
}

static void arp_pending_discard_device(net_device*dev){
	arp_pending**at,*pending,*discarded=NULL;
	if(!dev)return;
	spinlock_lock(&arp_lock);
	for(at=&arp_pending_packets;*at;){
		if((*at)->dev!=dev){at=&(*at)->next;continue;}
		pending=*at,*at=pending->next;
		pending->next=discarded,discarded=pending;
		arp_pending_count--;
	}
	spinlock_unlock(&arp_lock);
	while(discarded){
		pending=discarded,discarded=discarded->next;
		arp_pending_free(pending);
	}
}

int ipv4_arp_queue_packet(
	net_device*dev,uint32_t source,uint32_t address,
	const void*packet,size_t length
){
	arp_pending*pending,*entry;
	arp_entry*known;
	bool first=true;
	if(unlikely(!dev||!address||!packet||!length))RET(EINVAL);
	if(unlikely(length>UINT16_MAX))RET(EMSGSIZE);
	if(unlikely(!(pending=zalloc(sizeof(*pending))))||
		!(pending->packet=malloc(length))){
		free(pending);
		RET(ENOMEM);
	}
	memcpy(pending->packet,packet,length);
	pending->source=source,pending->address=address;
	pending->length=length,pending->retries=1;
	spinlock_lock(&arp_lock);
	known=arp_find_locked(dev,address);
	if(known&&has_bit(known->flags,ATF_COM)){
		spinlock_unlock(&arp_lock);
		arp_pending_free(pending);
		RET(EALREADY);
	}
	if(arp_pending_count>=ARP_PENDING_MAX){
		spinlock_unlock(&arp_lock);
		arp_pending_free(pending);
		RET(ENOBUFS);
	}
	for(entry=arp_pending_packets;entry;entry=entry->next)
		if(entry->dev==dev&&entry->address==address){first=false;break;}
	pending->dev=netdev_get(dev);
	if(!pending->dev){
		spinlock_unlock(&arp_lock);
		free(pending->packet),free(pending);
		RET(ENODEV);
	}
	pending->next=arp_pending_packets;
	arp_pending_packets=pending;
	arp_pending_count++;
	spinlock_unlock(&arp_lock);
	if(first)(void)arp_send_request(dev,source,address);
	return 0;
}

static int arp_retry_worker(void*arg){
	struct arp_retry_request{
		net_device*dev;
		uint32_t source,address;
	}requests[ARP_PENDING_MAX];
	arp_pending*pending,*completed=NULL,*expired=NULL;
	size_t count;
	(void)arg;
	for(;;){
		(void)wait_queue_wait_timeout(&arp_pending_wait,ARP_REQUEST_WAIT_MS);
		count=0;
		spinlock_lock(&arp_lock);
			for(arp_pending**at=&arp_pending_packets;*at;){
				arp_entry*known;
				pending=*at;
				known=arp_find_locked(pending->dev,pending->address);
				if(known&&has_bit(known->flags,ATF_COM)){
				*at=pending->next,pending->next=completed;
				completed=pending,arp_pending_count--;
				continue;
			}
			if(pending->retries>=ARP_REQUEST_RETRIES){
				*at=pending->next,pending->next=expired;
				expired=pending,arp_pending_count--;
				continue;
			}
			pending->retries++;
			if(count<ARRAYLEN(requests)){
				requests[count].dev=netdev_get(pending->dev);
				requests[count].source=pending->source;
				requests[count].address=pending->address;
				if(requests[count].dev)count++;
			}
			at=&pending->next;
		}
			spinlock_unlock(&arp_lock);
			while(completed){
				uint8_t hardware[ETH_ALEN];
				pending=completed,completed=completed->next;
				if(!ipv4_arp_lookup(pending->dev,pending->address,hardware,NULL))
					(void)ethernet_xmit(pending->dev,hardware,ETH_P_IP,
						pending->packet,pending->length);
				arp_pending_free(pending);
		}
		while(expired){
			pending=expired,expired=expired->next;
			arp_pending_free(pending);
		}
		for(size_t i=0;i<count;i++){
			(void)arp_send_request(requests[i].dev,
				requests[i].source,requests[i].address);
			netdev_put(requests[i].dev);
	}
	}
	return 0;
}

int ipv4_arp_resolve(
	net_device*dev,uint32_t source,uint32_t address,
	uint8_t hardware[ETH_ALEN],bool nonblock
){
	int r;
	if(unlikely(!dev||!address||!hardware))RET(EINVAL);
	r=arp_lookup_entry(dev,address,hardware,NULL);
	if(!r)return 0;
	if(r!=ENOENT)return r;
	if(nonblock)RET(EAGAIN);
	for(unsigned retry=0;retry<ARP_REQUEST_RETRIES;retry++){
		CHKRET(arp_send_request(dev,source,address));
		for(unsigned wait=0;wait<ARP_REQUEST_WAIT_MS/10;wait++){
			task_msleep(10);
			if(arp_lookup_entry(dev,address,hardware,NULL)==0)return 0;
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
	ipv4_address_info address;
	arp_packet reply;
	uint16_t operation;
	int r;
	(void)protocol;(void)packet_info;(void)private;
	if(unlikely(!dev||!data||length<sizeof(*packet)))RET(EINVAL);
	if(unlikely((r=netdev_get_info(dev,&info))!=0))return r;
	if(unlikely(ntohs(packet->hardware_type)!=ARPHRD_ETHER||
		ntohs(packet->protocol_type)!=ETH_P_IP||
		packet->hardware_length!=ETH_ALEN||
		packet->protocol_length!=sizeof(uint32_t)))RET(EPROTO);
	operation=ntohs(packet->operation);
	if(unlikely(operation!=ARPOP_REQUEST&&operation!=ARPOP_REPLY))RET(EPROTO);
	if(unlikely(!arp_hardware_valid(packet->sender_hardware)))RET(EPROTO);
	arp_learn(dev,packet->sender_protocol,packet->sender_hardware);
	arp_pending_flush(dev,packet->sender_protocol);
	if(operation!=ARPOP_REQUEST||
		!ipv4_address_on_device(dev,packet->target_protocol))return 0;
	memzero(&address,sizeof(address));
	if(unlikely(ipv4_address_get(dev,&address)!=0))return 0;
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
	return r?SETERR(r):0;
}

static net_packet_handler arp_packet_handler={
	.protocol=ETH_P_ARP,
	.receive=arp_packet_receive,
};

static void arp_packet_init(void){
	int r=net_packet_handler_register(&arp_packet_handler);
	if(r&&r!=EEXIST)log_warn("register ARP packet handler failed: %s",strerror(r));
	if(unlikely(!(arp_retry_task=task_create_kernel_ex(
		"arp-retry",arp_retry_worker,NULL,TASK_PRIORITY_DEFAULT,false
	)))){
		log_warn("create ARP retry worker failed: %s",strerror(errno?:ENOMEM));
		return;
	}
	if((r=task_start(arp_retry_task))!=0){
		log_warn("start ARP retry worker failed: %s",strerror(r));
		task_free(arp_retry_task),arp_retry_task=NULL;
	}
}
KERNEL_CONSTRUCTOR(arp_packet_init);

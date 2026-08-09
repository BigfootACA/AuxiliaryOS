/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv4 routing, packet input/output, and raw ICMP sockets.
 */

#define TAG "ipv4"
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
#include<net/route.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/ip_icmp.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/atomic.h>
#include<kernel/ethernet.h>
#include<kernel/task.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/ipv4.h>
#include<kernel/kernel.h>
#include<kernel/log.h>
#include<kernel/netdevice.h>
#include<kernel/sections.h>
#include<kernel/socket.h>
#include<kernel/spinlock.h>
#include<kernel/sync.h>
#include<kernel/task.h>
#include<kernel/poll.h>

#define IPV4_HEADER_LENGTH 20U
#define IPV4_SOCKET_BUFFER (64U*1024U)
#define IPV4_SOCKET_MAX 64U

typedef struct ipv4_address_entry{
	struct ipv4_address_entry*next;
	net_device*dev;
	uint32_t address;
	uint32_t netmask;
	uint32_t broadcast;
}ipv4_address_entry;

typedef struct ipv4_route_entry{
	struct ipv4_route_entry*next;
	net_device*dev;
	uint32_t destination;
	uint32_t gateway;
	uint32_t netmask;
	uint32_t source;
	uint32_t metric;
	uint32_t mtu;
	uint16_t flags;
}ipv4_route_entry;

typedef struct inet_endpoint inet_endpoint;

typedef struct inet_packet{
	list node;
	size_t length;
	uint32_t source;
	uint8_t data[];
}inet_packet;

struct inet_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex receive_lock;
	wait_queue read_wait;
	list_queue receive;
	inet_endpoint*next;
	size_t queued_bytes;
	uint32_t local;
	uint32_t peer;
	uint32_t bound_ifindex;
	int type;
	int protocol;
	uint8_t ttl;
	bool connected;
	bool broadcast;
	bool closed;
};

static spinlock ipv4_config_lock=spinlock_initiator;
static ipv4_address_entry*ipv4_addresses;
static ipv4_route_entry*ipv4_routes;
static size_t ipv4_address_count,ipv4_route_count;

static spinlock inet_socket_lock=spinlock_initiator;
static inet_endpoint*inet_sockets;
static size_t inet_socket_count;
static uint16_t ipv4_next_id;

static const socket_operations inet_operations;

uint16_t internet_checksum(const void*data,size_t length){
	const uint8_t*bytes=data;
	uint32_t sum=0;
	while(length>=2){
		sum+=((uint16_t)bytes[0]<<8)|bytes[1];
		bytes+=2,length-=2;
	}
	if(length)sum+=(uint16_t)bytes[0]<<8;
	while(sum>>16)sum=(sum&0xffffU)+(sum>>16);
	return htons((uint16_t)~sum);
}

static bool ipv4_mask_valid(uint32_t netmask,uint8_t*prefix){
	uint32_t mask=ntohl(netmask);
	bool zero=false;
	uint8_t bits=0;
	for(unsigned i=0;i<32;i++){
		bool set=(mask&(0x80000000U>>i))!=0;
		if(!set)zero=true;
		else if(zero)return false;
		else bits++;
	}
	if(prefix)*prefix=bits;
	return true;
}

static uint32_t ipv4_default_mask(uint32_t address){
	uint32_t host=ntohl(address);
	if(IN_CLASSA(host))return htonl(0xff000000U);
	if(IN_CLASSB(host))return htonl(0xffff0000U);
	if(IN_CLASSC(host))return htonl(0xffffff00U);
	return htonl(0xffffffffU);
}

static uint32_t ipv4_broadcast_value(uint32_t address,uint32_t netmask){
	return htonl(ntohl(address)|~ntohl(netmask));
}

static uint8_t ipv4_prefix_length(uint32_t netmask){
	uint8_t prefix=0;
	(void)ipv4_mask_valid(netmask,&prefix);
	return prefix;
}

static void ipv4_address_fill(
	const ipv4_address_entry*entry,ipv4_address_info*info
){
	net_device_info device;
	memzero(info,sizeof(*info));
	if(netdev_get_info(entry->dev,&device)==0){
		strlcpy(info->name,device.name,sizeof(info->name));
		info->ifindex=device.ifindex;
	}
	info->address=entry->address;
	info->netmask=entry->netmask;
	info->broadcast=entry->broadcast;
	info->prefix_length=ipv4_prefix_length(entry->netmask);
}

int ipv4_address_set(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast
){
	ipv4_address_entry*entry,*allocated=NULL;
	if(unlikely(!dev||!address))RET(EINVAL);
	if(!netmask)netmask=ipv4_default_mask(address);
	if(unlikely(!ipv4_mask_valid(netmask,NULL)))RET(EINVAL);
	if(!broadcast)broadcast=ipv4_broadcast_value(address,netmask);
	if(unlikely(!(allocated=zalloc(sizeof(*allocated)))))RET(ENOMEM);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)
		if(entry->dev==dev)break;
	if(!entry){
		if(ipv4_address_count>=IPV4_ADDRESS_MAX){
			spinlock_unlock(&ipv4_config_lock);
			free(allocated);
			RET(ENOSPC);
		}
		entry=allocated,allocated=NULL;
		entry->dev=netdev_get(dev);
		entry->next=ipv4_addresses;
		ipv4_addresses=entry;
		ipv4_address_count++;
	}
	entry->address=address;
	entry->netmask=netmask;
	entry->broadcast=broadcast;
	spinlock_unlock(&ipv4_config_lock);
	free(allocated);
	return 0;
}

int ipv4_address_delete(net_device*dev,uint32_t address){
	ipv4_address_entry**at,*entry;
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(at=&ipv4_addresses;*at;at=&(*at)->next)
		if((*at)->dev==dev&&(!address||(*at)->address==address))break;
	if(!*at){spinlock_unlock(&ipv4_config_lock);RET(EADDRNOTAVAIL);}
	entry=*at,*at=entry->next;
	ipv4_address_count--;
	spinlock_unlock(&ipv4_config_lock);
	netdev_put(entry->dev);
	free(entry);
	return 0;
}

int ipv4_address_get(net_device*dev,ipv4_address_info*info){
	ipv4_address_entry*entry;
	if(unlikely(!dev||!info))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)if(entry->dev==dev)break;
	if(entry)ipv4_address_fill(entry,info);
	spinlock_unlock(&ipv4_config_lock);
	return entry?0:SETERR(EADDRNOTAVAIL);
}

bool ipv4_address_is_local(uint32_t address){
	ipv4_address_entry*entry;
	bool found=false;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)
		if(entry->address==address){found=true;break;}
	spinlock_unlock(&ipv4_config_lock);
	return found;
}

bool ipv4_address_on_device(net_device*dev,uint32_t address){
	ipv4_address_entry*entry;
	bool found=false;
	if(!dev)return false;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&entry->address==address){found=true;break;}
	spinlock_unlock(&ipv4_config_lock);
	return found;
}

void ipv4_device_cleanup(net_device*dev){
	ipv4_address_entry**address_at,*address,*addresses=NULL;
	ipv4_route_entry**route_at,*route,*routes=NULL;
	if(!dev)return;
	ipv4_dhcp_device_cleanup(dev);
	spinlock_lock(&ipv4_config_lock);
	for(address_at=&ipv4_addresses;*address_at;){
		if((*address_at)->dev!=dev){address_at=&(*address_at)->next;continue;}
		address=*address_at,*address_at=address->next;
		address->next=addresses,addresses=address;
		ipv4_address_count--;
	}
	for(route_at=&ipv4_routes;*route_at;){
		if((*route_at)->dev!=dev){route_at=&(*route_at)->next;continue;}
		route=*route_at,*route_at=route->next;
		route->next=routes,routes=route;
		ipv4_route_count--;
	}
	spinlock_unlock(&ipv4_config_lock);
	while(addresses){
		address=addresses,addresses=address->next;
		netdev_put(address->dev);
		free(address);
	}
	while(routes){
		route=routes,routes=route->next;
		netdev_put(route->dev);
		free(route);
	}
	ipv4_arp_flush_device(dev);
}

int ipv4_address_snapshot(
	ipv4_address_info*out,size_t capacity,size_t*written,size_t*total
){
	ipv4_address_entry*entry;
	size_t used=0,count=0;
	if(unlikely(capacity&&!out))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next){
		if(used<capacity)ipv4_address_fill(entry,&out[used++]);
		count++;
	}
	spinlock_unlock(&ipv4_config_lock);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

static bool ipv4_route_same(
	const ipv4_route_entry*entry,const ipv4_route_info*route
){
	uint32_t destination=htonl(
		ntohl(route->destination)&ntohl(route->netmask)
	);
	if(entry->destination!=destination||entry->netmask!=route->netmask||
		entry->gateway!=route->gateway)return false;
	if(route->ifindex)return entry->dev->ifindex==route->ifindex;
	if(route->name[0]){
		net_device_info info;
		return netdev_get_info(entry->dev,&info)==0&&
			!strcmp(info.name,route->name);
	}
	return true;
}

int ipv4_route_add(const ipv4_route_info*route){
	ipv4_route_entry*entry,*allocated;
	net_device*dev;
	uint32_t destination;
	if(unlikely(!route||(!route->netmask&&route->destination)))RET(EINVAL);
	if(unlikely(!ipv4_mask_valid(route->netmask,NULL)))RET(EINVAL);
	if(unlikely(!(route->flags&RTF_UP)))RET(EINVAL);
	if(route->ifindex)dev=netdev_get_by_index(route->ifindex);
	else dev=netdev_get_by_name(route->name);
	if(unlikely(!dev))return errno?:ENODEV;
	destination=htonl(ntohl(route->destination)&ntohl(route->netmask));
	if(unlikely(!(allocated=zalloc(sizeof(*allocated))))){netdev_put(dev);RET(ENOMEM);}
	allocated->dev=dev;
	allocated->destination=destination;
	allocated->gateway=route->gateway;
	allocated->netmask=route->netmask;
	allocated->source=route->source;
	allocated->metric=route->metric;
	allocated->mtu=route->mtu;
	allocated->flags=route->flags;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_routes;entry;entry=entry->next)
		if(ipv4_route_same(entry,route))break;
	if(entry){spinlock_unlock(&ipv4_config_lock);netdev_put(dev);free(allocated);RET(EEXIST);}
	if(ipv4_route_count>=IPV4_ROUTE_MAX){
		spinlock_unlock(&ipv4_config_lock);
		netdev_put(dev),free(allocated);
		RET(ENOSPC);
	}
	allocated->next=ipv4_routes;
	ipv4_routes=allocated;
	ipv4_route_count++;
	spinlock_unlock(&ipv4_config_lock);
	return 0;
}

int ipv4_route_delete(const ipv4_route_info*route){
	ipv4_route_entry**at,*entry;
	if(unlikely(!route))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(at=&ipv4_routes;*at;at=&(*at)->next)
		if(ipv4_route_same(*at,route))break;
	if(!*at){spinlock_unlock(&ipv4_config_lock);RET(ESRCH);}
	entry=*at,*at=entry->next;
	ipv4_route_count--;
	spinlock_unlock(&ipv4_config_lock);
	netdev_put(entry->dev);
	free(entry);
	return 0;
}

static void ipv4_route_fill(
	const ipv4_route_entry*entry,ipv4_route_info*info
){
	net_device_info device;
	memzero(info,sizeof(*info));
	if(netdev_get_info(entry->dev,&device)==0){
		strlcpy(info->name,device.name,sizeof(info->name));
		info->ifindex=device.ifindex;
	}
	info->destination=entry->destination;
	info->gateway=entry->gateway;
	info->netmask=entry->netmask;
	info->source=entry->source;
	info->metric=entry->metric;
	info->mtu=entry->mtu;
	info->flags=entry->flags;
}

int ipv4_route_snapshot(
	ipv4_route_info*out,size_t capacity,size_t*written,size_t*total
){
	ipv4_address_entry*address;
	ipv4_route_entry*route;
	size_t used=0,count=0;
	if(unlikely(capacity&&!out))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(address=ipv4_addresses;address;address=address->next){
		if(used<capacity){
			ipv4_route_info*info=&out[used++];
			ipv4_address_info address_info;
			ipv4_address_fill(address,&address_info);
			memzero(info,sizeof(*info));
			strlcpy(info->name,address_info.name,sizeof(info->name));
			info->ifindex=address_info.ifindex;
			info->destination=htonl(
				ntohl(address->address)&ntohl(address->netmask)
			);
			info->netmask=address->netmask;
			info->source=address->address;
			info->flags=RTF_UP;
			info->connected=true;
		}
		count++;
	}
	for(route=ipv4_routes;route;route=route->next){
		if(used<capacity)ipv4_route_fill(route,&out[used++]);
		count++;
	}
	spinlock_unlock(&ipv4_config_lock);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

int ipv4_route_resolve(
	uint32_t destination,uint32_t bound_ifindex,
	net_device**device,uint32_t*source,uint32_t*next_hop
){
	ipv4_address_entry*address,*selected_address=NULL;
	ipv4_route_entry*route,*selected_route=NULL;
	uint8_t best_prefix=0,prefix;
	uint32_t best_metric=UINT32_MAX;
	if(unlikely(!device||!source||!next_hop))RET(EINVAL);
	*device=NULL,*source=0,*next_hop=0;
	spinlock_lock(&ipv4_config_lock);
	for(address=ipv4_addresses;address;address=address->next){
		if(bound_ifindex&&address->dev->ifindex!=bound_ifindex)continue;
		if((ntohl(destination)&ntohl(address->netmask))!=
		   (ntohl(address->address)&ntohl(address->netmask)))continue;
		prefix=ipv4_prefix_length(address->netmask);
		if(!selected_address||prefix>best_prefix){
			selected_address=address,selected_route=NULL;
			best_prefix=prefix,best_metric=0;
		}
	}
	for(route=ipv4_routes;route;route=route->next){
		if(!(route->flags&RTF_UP))continue;
		if(bound_ifindex&&route->dev->ifindex!=bound_ifindex)continue;
		if((ntohl(destination)&ntohl(route->netmask))!=ntohl(route->destination))
			continue;
		prefix=ipv4_prefix_length(route->netmask);
		if((!selected_address&&!selected_route)||prefix>best_prefix||
		   (prefix==best_prefix&&route->metric<best_metric)){
			selected_route=route,selected_address=NULL;
			best_prefix=prefix,best_metric=route->metric;
		}
	}
	if(selected_address){
		*device=netdev_get(selected_address->dev);
		*source=selected_address->address;
		*next_hop=destination;
	}else if(selected_route){
		*device=netdev_get(selected_route->dev);
		*source=selected_route->source;
		*next_hop=selected_route->gateway?:destination;
		if(!*source)for(address=ipv4_addresses;address;address=address->next)
			if(address->dev==selected_route->dev){*source=address->address;break;}
	}
	spinlock_unlock(&ipv4_config_lock);
	if(!*device)RET(ENETUNREACH);
	if(!*source){netdev_put(*device),*device=NULL;RET(EADDRNOTAVAIL);}
	return 0;
}

static bool ipv4_destination_local(net_device*dev,uint32_t destination){
	ipv4_address_entry*entry;
	net_device_info info;
	bool local=destination==htonl(INADDR_BROADCAST);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry&&!local;entry=entry->next){
		if(entry->address==destination)local=true;
		else if(entry->dev==dev&&entry->broadcast==destination)local=true;
	}
	spinlock_unlock(&ipv4_config_lock);
	if(!local&&dev&&netdev_get_info(dev,&info)==0&&info.type==ARPHRD_LOOPBACK)
		local=(ntohl(destination)&0xff000000U)==0x7f000000U;
	return local;
}

static int ipv4_link_output(
	net_device*dev,uint32_t source,uint32_t destination,uint32_t next_hop,
	const void*packet,size_t length,bool nonblock
){
	net_device_info info;
	uint8_t hardware[ETH_ALEN];
	int r;
	static const uint8_t broadcast[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xff,
	};
	CHKRET(netdev_get_info(dev,&info));
	if(info.type==ARPHRD_LOOPBACK||ipv4_destination_local(dev,destination)){
		net_packet_info packet_info={.packet_type=PACKET_OUTGOING,.outgoing=true};
		(void)netdev_packet_outgoing(dev,ETH_P_IP,packet,length,&packet_info);
		packet_info.packet_type=PACKET_LOOPBACK,packet_info.outgoing=false;
		return netdev_receive_info(dev,ETH_P_IP,packet,length,&packet_info);
	}
	if(info.type!=ARPHRD_ETHER)RET(EAFNOSUPPORT);
	if(destination==htonl(INADDR_BROADCAST))memcpy(hardware,broadcast,ETH_ALEN);
	else if(IN_MULTICAST(ntohl(destination))){
		uint32_t host=ntohl(destination);
		hardware[0]=0x01,hardware[1]=0x00,hardware[2]=0x5e;
		hardware[3]=(uint8_t)((host>>16)&0x7f);
		hardware[4]=(uint8_t)(host>>8),hardware[5]=(uint8_t)host;
	}else{
		ipv4_address_info address;
		if(ipv4_address_get(dev,&address)==0&&address.broadcast==destination)
			memcpy(hardware,broadcast,ETH_ALEN);
		else{
			r=ipv4_arp_resolve(dev,source,next_hop,hardware,nonblock);
			if(r==EAGAIN){
				if((r=ipv4_arp_queue_packet(
					dev,source,next_hop,packet,length
				))==0)return 0;
				if(r!=EALREADY)return r;
				CHKRET(ipv4_arp_resolve(
					dev,source,next_hop,hardware,true
				));
			}else if(r)return r;
		}
	}
	return ethernet_xmit(dev,hardware,ETH_P_IP,packet,length);
}

int ipv4_output(
	uint8_t protocol,uint32_t source,uint32_t destination,
	const void*payload,size_t length,uint8_t ttl,uint32_t bound_ifindex,
	bool nonblock
){
	net_device*dev=NULL;
	net_device_info info;
	struct iphdr*header;
	uint8_t*packet;
	uint32_t selected_source,next_hop;
	size_t total;
	int r;
	if(unlikely((!payload&&length)||!destination))RET(EDESTADDRREQ);
	if(unlikely(length>UINT16_MAX-IPV4_HEADER_LENGTH))RET(EMSGSIZE);
	CHKRET(ipv4_route_resolve(
		destination,bound_ifindex,&dev,&selected_source,&next_hop
	));
	if(source&&source!=selected_source&&!ipv4_address_on_device(dev,source)){
		r=EADDRNOTAVAIL;
		goto done;
	}
	if(!source)source=selected_source;
	if(unlikely((r=netdev_get_info(dev,&info))!=0))goto done;
	total=IPV4_HEADER_LENGTH+length;
	if(total>info.mtu){r=EMSGSIZE;goto done;}
	if(unlikely(!(packet=zalloc(total)))){r=ENOMEM;goto done;}
	header=(struct iphdr*)packet;
	header->version=IPVERSION,header->ihl=IPV4_HEADER_LENGTH/4;
	header->tot_len=htons((uint16_t)total);
	spinlock_lock(&ipv4_config_lock);
	header->id=htons(++ipv4_next_id);
	spinlock_unlock(&ipv4_config_lock);
	header->frag_off=htons(IP_DF);
	header->ttl=ttl?:IPDEFTTL;
	header->protocol=protocol;
	header->saddr=source,header->daddr=destination;
	header->check=internet_checksum(header,IPV4_HEADER_LENGTH);
	if(length)memcpy(packet+IPV4_HEADER_LENGTH,payload,length);
	r=ipv4_link_output(
		dev,source,destination,next_hop,packet,total,nonblock
	);
	free(packet);
	done:
	netdev_put(dev);
	return r?SETERR(r):0;
}

static inet_endpoint*inet_endpoint_get(inet_endpoint*endpoint){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

static void inet_packet_free(inet_packet*packet){free(packet);}

static void inet_endpoint_put(inet_endpoint*endpoint){
	list*node;
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	while((node=list_queue_pop(&endpoint->receive))){
		container_val(packet,node,inet_packet,node);
		inet_packet_free(packet);
	}
	free(endpoint);
}

static inet_endpoint*inet_endpoint_new(int type,int protocol){
	inet_endpoint*endpoint;
	if(unlikely(!(endpoint=zalloc(sizeof(*endpoint)))))return NULL;
	atomic_set(&endpoint->refs,1);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->receive_lock,"inet-receive");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("inet-read");
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->type=type,endpoint->protocol=protocol,endpoint->ttl=IPDEFTTL;
	spinlock_lock(&inet_socket_lock);
	if(inet_socket_count>=IPV4_SOCKET_MAX){
		spinlock_unlock(&inet_socket_lock);
		free(endpoint);
		SETERR(ENFILE);
		return NULL;
	}
	endpoint->next=inet_sockets;
	inet_sockets=endpoint;
	inet_socket_count++;
	inet_endpoint_get(endpoint); /* protocol registry ownership */
	spinlock_unlock(&inet_socket_lock);
	return endpoint;
}

static void inet_endpoint_remove(inet_endpoint*endpoint){
	inet_endpoint**at;
	bool removed=false;
	spinlock_lock(&inet_socket_lock);
	for(at=&inet_sockets;*at&&*at!=endpoint;at=&(*at)->next);
	if(*at){
		*at=endpoint->next;
		endpoint->next=NULL;
		inet_socket_count--;
		removed=true;
	}
	spinlock_unlock(&inet_socket_lock);
	if(removed)inet_endpoint_put(endpoint);
}

static int inet_enqueue(
	inet_endpoint*endpoint,uint32_t source,const void*data,size_t length
){
	inet_packet*packet;
	if(unlikely(length>IPV4_SOCKET_BUFFER||
		length>SIZE_MAX-sizeof(*packet)))RET(EOVERFLOW);
	if(unlikely(!(packet=malloc(sizeof(*packet)+length))))RET(ENOMEM);
	packet->length=length,packet->source=source;
	if(length)memcpy(packet->data,data,length);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed||endpoint->queued_bytes>IPV4_SOCKET_BUFFER-length){
		spinlock_unlock(&endpoint->lock);
		free(packet);
		RET(endpoint->closed?EBADF:ENOBUFS);
	}
	list_queue_push(&endpoint->receive,&packet->node);
	endpoint->queued_bytes+=length;
	wait_queue_wake(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static void ipv4_deliver_raw(
	net_device*dev,const struct iphdr*header,size_t total,size_t header_length
){
	inet_endpoint*selected[IPV4_SOCKET_MAX];
	inet_endpoint*endpoint;
	size_t count=0;
	spinlock_lock(&inet_socket_lock);
	for(endpoint=inet_sockets;endpoint;endpoint=endpoint->next){
		if(endpoint->protocol!=header->protocol)continue;
		spinlock_lock(&endpoint->lock);
		if(!endpoint->closed&&(!endpoint->local||endpoint->local==header->daddr)&&
		   (!endpoint->connected||endpoint->peer==header->saddr)&&
		   (!endpoint->bound_ifindex||endpoint->bound_ifindex==dev->ifindex))
			selected[count++]=inet_endpoint_get(endpoint);
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&inet_socket_lock);
	for(size_t i=0;i<count;i++){
		endpoint=selected[i];
		if(endpoint->type==SOCK_RAW)
			(void)inet_enqueue(endpoint,header->saddr,header,total);
		else (void)inet_enqueue(
			endpoint,header->saddr,(const uint8_t*)header+header_length,
			total-header_length
		);
		inet_endpoint_put(endpoint);
	}
}

static int ipv4_input(
	net_device*dev,const void*packet,size_t length
){
	const struct iphdr*header=packet;
	size_t header_length,total;
	uint16_t fragments;
	if(unlikely(!dev||!packet||length<IPV4_HEADER_LENGTH))RET(EINVAL);
	if(unlikely(header->version!=IPVERSION||header->ihl<5))RET(EPROTO);
	header_length=(size_t)header->ihl*4;
	if(unlikely(header_length>length))RET(EPROTO);
	total=ntohs(header->tot_len);
	if(unlikely(total<header_length||total>length))RET(EPROTO);
	if(unlikely(internet_checksum(header,header_length)!=0))RET(EBADMSG);
	fragments=ntohs(header->frag_off);
	if(unlikely(fragments&(IP_MF|IP_OFFMASK)))RET(EOPNOTSUPP);
	if(!ipv4_destination_local(dev,header->daddr))RET(EHOSTUNREACH);
	if(header->protocol==IPPROTO_ICMP){
		const struct icmphdr*icmp=(const void*)((const uint8_t*)header+header_length);
		size_t icmp_length=total-header_length;
		uint8_t*reply;
		int r;
		if(unlikely(icmp_length<sizeof(*icmp)||
		   internet_checksum(icmp,icmp_length)!=0))RET(EBADMSG);
		ipv4_deliver_raw(dev,header,total,header_length);
		if(icmp->type!=ICMP_ECHO||icmp->code!=0||
		   header->daddr==htonl(INADDR_BROADCAST))return 0;
		if(unlikely(!(reply=malloc(icmp_length))))RET(ENOMEM);
		memcpy(reply,icmp,icmp_length);
		((struct icmphdr*)reply)->type=ICMP_ECHOREPLY;
		((struct icmphdr*)reply)->checksum=0;
		((struct icmphdr*)reply)->checksum=internet_checksum(reply,icmp_length);
		r=ipv4_output(
			IPPROTO_ICMP,header->daddr,header->saddr,reply,icmp_length,
			IPDEFTTL,0,false
		);
		free(reply);
		return r;
	}
	ipv4_deliver_raw(dev,header,total,header_length);
	return 0;
}

static int ipv4_packet_receive(
	net_device*dev,uint16_t protocol,
	const void*packet,size_t length,const net_packet_info*packet_info,
	void*private
){
	(void)protocol;(void)packet_info;(void)private;
	return ipv4_input(dev,packet,length);
}

static net_packet_handler ipv4_packet_handler={
	.protocol=ETH_P_IP,
	.receive=ipv4_packet_receive,
};

static int inet_address_parse(
	const socket_address*address,bool allow_unspec,struct sockaddr_in*out
){
	sa_family_t family;
	if(unlikely(!address||!out||address->length<sizeof(family)))RET(EINVAL);
	memcpy(&family,address->data,sizeof(family));
	if(allow_unspec&&family==AF_UNSPEC){memzero(out,sizeof(*out));return 1;}
	if(unlikely(family!=AF_INET))RET(EAFNOSUPPORT);
	if(unlikely(address->length<sizeof(*out)))RET(EINVAL);
	memcpy(out,address->data,sizeof(*out));
	if(unlikely(out->sin_port!=0))RET(EINVAL);
	return 0;
}

static void inet_address_store(socket_address*address,uint32_t value){
	struct sockaddr_in in={
		.sin_family=AF_INET,.sin_addr={.s_addr=value},
	};
	memzero(address,sizeof(*address));
	address->length=sizeof(in);
	memcpy(address->data,&in,sizeof(in));
}

static int inet_release(socket*sock){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	list_queue packets=list_queue_initiator;
	list*node;
	if(!endpoint)return 0;
	sock->private=NULL;
	inet_endpoint_remove(endpoint);
	spinlock_lock(&endpoint->lock);
	endpoint->closed=true;
	packets=endpoint->receive;
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->queued_bytes=0;
	wait_queue_wake(&endpoint->read_wait);
	spinlock_unlock(&endpoint->lock);
	while((node=list_queue_pop(&packets))){
		container_val(packet,node,inet_packet,node);
		inet_packet_free(packet);
	}
	inet_endpoint_put(endpoint);
	return 0;
}

static int inet_bind(socket*sock,const socket_address*address){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_in in;
	int r;
	if(unlikely(!endpoint))RET(EINVAL);
	if((r=inet_address_parse(address,false,&in))!=0)return r;
	if(in.sin_addr.s_addr&&!ipv4_address_is_local(in.sin_addr.s_addr))
		RET(EADDRNOTAVAIL);
	spinlock_lock(&endpoint->lock);
	endpoint->local=in.sin_addr.s_addr;
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static int inet_connect(
	socket*sock,const socket_address*address,int flags
){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_in in;
	int r;
	(void)flags;
	if(unlikely(!endpoint))RET(EINVAL);
	r=inet_address_parse(address,true,&in);
	if(r!=0&&r!=1)return r;
	spinlock_lock(&endpoint->lock);
	if(r==1||!in.sin_addr.s_addr){
		endpoint->peer=0,endpoint->connected=false;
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

static int inet_getname(socket*sock,socket_address*address,bool peer){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t value;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(peer&&!endpoint->connected){spinlock_unlock(&endpoint->lock);RET(ENOTCONN);}
	value=peer?endpoint->peer:endpoint->local;
	spinlock_unlock(&endpoint->lock);
	inet_address_store(address,value);
	return 0;
}

static int inet_sendmsg(
	socket*sock,socket_message*message,size_t*sent
){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	struct sockaddr_in destination_address;
	uint8_t*payload=NULL;
	uint32_t destination,source,ifindex;
	uint8_t ttl;
	int r=0;
	if(sent)*sent=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(MSG_DONTWAIT|MSG_DONTROUTE|MSG_NOSIGNAL)))
		RET(EOPNOTSUPP);
	if(endpoint->protocol==0)RET(EOPNOTSUPP);
	if(unlikely(message->length<sizeof(struct icmphdr)))RET(EINVAL);
	if(message->has_name){
		if((r=inet_address_parse(&message->name,false,&destination_address))!=0)
			return r;
		destination=destination_address.sin_addr.s_addr;
	}else{
		spinlock_lock(&endpoint->lock);
		if(!endpoint->connected)r=EDESTADDRREQ;
		destination=endpoint->peer;
		spinlock_unlock(&endpoint->lock);
		if(r)return SETERR(r);
	}
	if(unlikely(!(payload=malloc(message->length))))RET(ENOMEM);
	if(unlikely(socket_message_read(message,0,payload,message->length)!=0)){
		free(payload);
		RET(EFAULT);
	}
	spinlock_lock(&endpoint->lock);
	source=endpoint->local,ifindex=endpoint->bound_ifindex,ttl=endpoint->ttl;
	spinlock_unlock(&endpoint->lock);
	r=ipv4_output(
		(uint8_t)endpoint->protocol,source,destination,payload,message->length,
		ttl,ifindex,has_bit(message->flags,MSG_DONTWAIT)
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
	int r=0;
	bool peek;
	if(received)*received=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC)))
		RET(EOPNOTSUPP);
	peek=has_bit(message->flags,MSG_PEEK);
	if(unlikely((r=mutex_lock(&endpoint->receive_lock))!=0))return r;
	spinlock_lock(&endpoint->lock);
	while(!(node=endpoint->receive.head)){
		if(endpoint->closed)goto done;
		if(has_bit(message->flags,MSG_DONTWAIT)){r=EAGAIN;goto done;}
		if((r=wait_queue_wait_guarded(
			&endpoint->read_wait,&endpoint->lock
		))!=0)goto done;
	}
	container_val(found,node,inet_packet,node);
	packet=found;
	copy=MIN(message->length,packet->length);
	if(copy<packet->length)message->result_flags|=MSG_TRUNC;
	if(message->has_name)inet_address_store(&message->name,packet->source);
	spinlock_unlock(&endpoint->lock);
	if(copy&&unlikely(socket_message_write(message,0,packet->data,copy)!=0)){
		r=EFAULT;
		goto unlocked;
	}
	reported=has_bit(message->flags,MSG_TRUNC)?packet->length:copy;
	if(!peek){
		spinlock_lock(&endpoint->lock);
		list_queue_remove(&endpoint->receive,&packet->node);
		if(endpoint->queued_bytes>=packet->length)
			endpoint->queued_bytes-=packet->length;
		else endpoint->queued_bytes=0;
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
	return r?SETERR(r):0;
}

static uint32_t inet_poll(socket*sock,poll_table*table){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t mask=0;
	if(unlikely(!endpoint))return POLLNVAL;
	poll_wait(sock->file,&endpoint->read_wait,table);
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

static int inet_option_write_int(
	socket_buffer*value,socklen_t*length,int result
){
	size_t copy;
	if(unlikely(!value||!length))RET(EINVAL);
	copy=MIN((size_t)*length,sizeof(result));
	if(copy&&socket_buffer_write(value,0,&result,copy)!=0)RET(EFAULT);
	*length=sizeof(result);
	return 0;
}

static int inet_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	inet_endpoint*endpoint=sock?sock->private:NULL;
	net_device*dev;
	char name[IFNAMSIZ];
	int number,r;
	if(unlikely(!endpoint||!value))RET(EINVAL);
	if(level==SOL_IP){
		if(option!=IP_TTL)RET(ENOPROTOOPT);
		if((r=inet_option_read_int(value,&number))!=0)return r;
		if(unlikely(number<1||number>255))RET(EINVAL);
		spinlock_lock(&endpoint->lock);
		endpoint->ttl=(uint8_t)number;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(level!=SOL_SOCKET)RET(ENOPROTOOPT);
	switch(option){
		case SO_BROADCAST:
			if((r=inet_option_read_int(value,&number))!=0)return r;
			spinlock_lock(&endpoint->lock);
			endpoint->broadcast=number!=0;
			spinlock_unlock(&endpoint->lock);
			return 0;
		case SO_BINDTOIFINDEX:
			if((r=inet_option_read_int(value,&number))!=0)return r;
			if(number<0)RET(EINVAL);
			if(number&&unlikely(!(dev=netdev_get_by_index((uint32_t)number))))
				return errno?:ENODEV;
			if(number)netdev_put(dev);
			spinlock_lock(&endpoint->lock);
			endpoint->bound_ifindex=(uint32_t)number;
			spinlock_unlock(&endpoint->lock);
			return 0;
		case SO_BINDTODEVICE:
			if(value->length>=sizeof(name))RET(ENODEV);
			memzero(name,sizeof(name));
			if(value->length&&socket_buffer_read(
				value,0,name,value->length
			)!=0)RET(EFAULT);
			if(!name[0])number=0;
			else{
				if(unlikely(!(dev=netdev_get_by_name(name))))return errno?:ENODEV;
				number=(int)dev->ifindex;
				netdev_put(dev);
			}
			spinlock_lock(&endpoint->lock);
			endpoint->bound_ifindex=(uint32_t)number;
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
	if(level==SOL_IP&&option==IP_TTL)number=endpoint->ttl;
	else if(level==SOL_SOCKET&&option==SO_BROADCAST)number=endpoint->broadcast?1:0;
	else if(level==SOL_SOCKET&&option==SO_BINDTOIFINDEX)
		number=(int)endpoint->bound_ifindex;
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
	if(unlikely(!sock))RET(EINVAL);
	if(sock->type==SOCK_DGRAM){
		if(protocol!=0&&protocol!=IPPROTO_ICMP)RET(EPROTONOSUPPORT);
	}else if(sock->type==SOCK_RAW){
		if(protocol!=IPPROTO_ICMP)RET(EPROTONOSUPPORT);
	}else RET(ESOCKTNOSUPPORT);
	if(unlikely(!(endpoint=inet_endpoint_new(sock->type,protocol))))
		return errno?:ENOMEM;
	sock->private=endpoint;
	sock->ops=&inet_operations;
	return 0;
}

static socket_family inet_family={
	.family=AF_INET,
	.create=inet_create,
};
REGISTER_SOCKET_FAMILY(inet_family);

static void ipv4_packet_init(void){
	int r=net_packet_handler_register(&ipv4_packet_handler);
	if(r&&r!=EEXIST)log_warn("register IPv4 packet handler failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(ipv4_packet_init);

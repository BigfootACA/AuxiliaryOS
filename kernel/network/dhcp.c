/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Small kernel DHCP client used to obtain an IPv4 lease for Ethernet devices.
 */

#define TAG "dhcp"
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
#include<net/route.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<linux/if_ether.h>
#include<kernel/ethernet.h>
#include<kernel/ipv4.h>
#include<kernel/log.h>
#include<kernel/netdevice.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/task.h>
#include<kernel/timer.h>

#define DHCP_CLIENT_PORT 68U
#define DHCP_SERVER_PORT 67U
#define DHCP_MAGIC_COOKIE 0x63825363U
#define DHCP_OPTION_PAD 0U
#define DHCP_OPTION_SUBNET_MASK 1U
#define DHCP_OPTION_ROUTER 3U
#define DHCP_OPTION_REQUESTED_IP 50U
#define DHCP_OPTION_LEASE_TIME 51U
#define DHCP_OPTION_MESSAGE_TYPE 53U
#define DHCP_OPTION_SERVER_ID 54U
#define DHCP_OPTION_PARAMETER_LIST 55U
#define DHCP_OPTION_END 255U
#define DHCP_DISCOVER 1U
#define DHCP_OFFER 2U
#define DHCP_REQUEST 3U
#define DHCP_ACK 5U
#define DHCP_NAK 6U
#define DHCP_RETRY_MS 1000U
#define DHCP_MAX_ATTEMPTS 3U
#define DHCP_DEFAULT_LEASE 3600U
#define DHCP_SCAN_MS 1000U

typedef struct dhcp_udp_header{
	uint16_t source;
	uint16_t destination;
	uint16_t length;
	uint16_t checksum;
}__attribute__((packed))dhcp_udp_header;

typedef struct dhcp_header{
	uint8_t operation;
	uint8_t hardware_type;
	uint8_t hardware_length;
	uint8_t hops;
	uint32_t xid;
	uint16_t seconds;
	uint16_t flags;
	uint32_t client_address;
	uint32_t your_address;
	uint32_t server_address;
	uint32_t relay_address;
	uint8_t client_hardware[16];
	uint8_t server_name[64];
	uint8_t boot_file[128];
	uint32_t cookie;
	uint8_t options[312];
}__attribute__((packed))dhcp_header;

typedef enum dhcp_state{
	DHCP_STATE_INIT,
	DHCP_STATE_SELECTING,
	DHCP_STATE_REQUESTING,
	DHCP_STATE_BOUND,
}dhcp_state;

typedef struct dhcp_client dhcp_client;
struct dhcp_client{
	dhcp_client*next;
	net_device*dev;
	uint32_t xid;
	uint8_t hardware[ETH_ALEN];
	uint32_t offered_address;
	uint32_t netmask;
	uint32_t router;
	uint32_t server;
	uint32_t lease_seconds;
	uint64_t deadline;
	unsigned attempts;
	dhcp_state state;
	bool event;
};

static spinlock dhcp_lock=spinlock_initiator;
static wait_queue dhcp_wait=wait_queue_initiator("dhcp");
static dhcp_client*dhcp_clients;
static task*dhcp_worker_task;

static dhcp_client*dhcp_find_locked(net_device*dev){
	dhcp_client*client;
	for(client=dhcp_clients;client;client=client->next)
		if(client->dev==dev)return client;
	return NULL;
}

static uint32_t dhcp_new_xid(net_device*dev,const uint8_t hardware[ETH_ALEN]){
	uint64_t tick=timer_read_tick();
	uint32_t value=(uint32_t)tick^(uint32_t)(tick>>32)^(uint32_t)(uintptr_t)dev;
	for(size_t i=0;i<ETH_ALEN;i++)value=value*33U+hardware[i];
	return value?:0x13572468U;
}

static int dhcp_append_option(
	dhcp_header*packet,size_t*used,uint8_t type,const void*data,size_t length
){
	if(!packet||!used||(!data&&length)||length>255||
		*used>sizeof(packet->options)-length-2)RET(ENOSPC);
	packet->options[(*used)++]=type;
	packet->options[(*used)++]=(uint8_t)length;
	if(length)memcpy(packet->options+*used,data,length);
	*used+=length;
	return 0;
}

static int dhcp_send(
	dhcp_client*client,uint8_t message_type,uint32_t requested,uint32_t server
){
	static const uint8_t broadcast[ETH_ALEN]={0xff,0xff,0xff,0xff,0xff,0xff};
	static const uint8_t parameters[]={
		DHCP_OPTION_SUBNET_MASK,DHCP_OPTION_ROUTER,DHCP_OPTION_LEASE_TIME,
		DHCP_OPTION_SERVER_ID,
	};
	uint8_t packet[sizeof(struct iphdr)+sizeof(dhcp_udp_header)+sizeof(dhcp_header)];
	struct iphdr*ip=(struct iphdr*)packet;
	dhcp_udp_header*udp=(dhcp_udp_header*)(packet+sizeof(*ip));
	dhcp_header*dhcp=(dhcp_header*)(packet+sizeof(*ip)+sizeof(*udp));
	net_device_info info;
	size_t options=0,total=sizeof(*ip)+sizeof(*udp)+sizeof(*dhcp);
	uint8_t type=message_type;
	uint32_t value;
	if(unlikely(!client||!client->dev))RET(EINVAL);
	CHKRET(netdev_get_info(client->dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))
		RET(EAFNOSUPPORT);
	memzero(packet,sizeof(packet));
	ip->version=IPVERSION;
	ip->ihl=sizeof(*ip)/4;
	ip->tot_len=htons((uint16_t)total);
	ip->id=htons((uint16_t)client->xid);
	ip->frag_off=htons(IP_DF);
	ip->ttl=IPDEFTTL;
	ip->protocol=IPPROTO_UDP;
	ip->saddr=0;
	ip->daddr=htonl(INADDR_BROADCAST);
	ip->check=internet_checksum(ip,sizeof(*ip));
	udp->source=htons(DHCP_CLIENT_PORT);
	udp->destination=htons(DHCP_SERVER_PORT);
	udp->length=htons((uint16_t)(sizeof(*udp)+sizeof(*dhcp)));
	/* A zero UDP checksum is valid for IPv4 and is accepted by DHCP servers. */
	udp->checksum=0;
	dhcp->operation=1;
	dhcp->hardware_type=ARPHRD_ETHER;
	dhcp->hardware_length=ETH_ALEN;
	dhcp->xid=htonl(client->xid);
	dhcp->flags=htons(0x8000U);
	memcpy(dhcp->client_hardware,info.dev_addr,ETH_ALEN);
	dhcp->cookie=htonl(DHCP_MAGIC_COOKIE);
	CHKRET(dhcp_append_option(dhcp,&options,DHCP_OPTION_MESSAGE_TYPE,&type,1));
	if(message_type==DHCP_REQUEST){
		value=requested;
		CHKRET(dhcp_append_option(dhcp,&options,DHCP_OPTION_REQUESTED_IP,
			&value,sizeof(value)));
		value=server;
		CHKRET(dhcp_append_option(dhcp,&options,DHCP_OPTION_SERVER_ID,
			&value,sizeof(value)));
	}
	CHKRET(dhcp_append_option(dhcp,&options,DHCP_OPTION_PARAMETER_LIST,
		parameters,sizeof(parameters)));
	dhcp->options[options++]=DHCP_OPTION_END;
	total=sizeof(*ip)+sizeof(*udp)+offsetof(dhcp_header,options)+options;
	ip->tot_len=htons((uint16_t)total);
	udp->length=htons((uint16_t)(total-sizeof(*ip)));
	return ethernet_xmit(client->dev,broadcast,ETH_P_IP,packet,total);
}

static bool dhcp_option_find(
	const dhcp_header*packet,size_t length,uint8_t wanted,
	const uint8_t**value,size_t*value_length
){
	const uint8_t*at=packet->options;
	const uint8_t*end=(const uint8_t*)packet+length;
	while(at<end){
		uint8_t type=*at++;
		uint8_t size;
		if(type==DHCP_OPTION_PAD)continue;
		if(type==DHCP_OPTION_END)break;
		if(at>=end||(size_t)(end-at)<1)return false;
		size=*at++;
		if((size_t)(end-at)<size)return false;
		if(type==wanted){
			if(value)*value=at;
			if(value_length)*value_length=size;
			return true;
		}
		at+=size;
	}
	return false;
}

static uint32_t dhcp_option_u32(const dhcp_header*packet,size_t length,uint8_t type){
	const uint8_t*value;
	size_t value_length;
	uint32_t result;
	if(!dhcp_option_find(packet,length,type,&value,&value_length)||value_length<4)
		return 0;
	memcpy(&result,value,sizeof(result));
	return result;
}

static void dhcp_client_packet(
	dhcp_client*client,const dhcp_header*packet,size_t length
){
	const uint8_t*value;
	size_t value_length;
	uint8_t type;
	if(!dhcp_option_find(packet,length,DHCP_OPTION_MESSAGE_TYPE,&value,&value_length)||
		value_length<1)return;
	type=value[0];
	if(type==DHCP_OFFER&&client->state==DHCP_STATE_SELECTING){
		client->offered_address=packet->your_address;
		client->server=dhcp_option_u32(packet,length,DHCP_OPTION_SERVER_ID);
		client->netmask=dhcp_option_u32(packet,length,DHCP_OPTION_SUBNET_MASK);
		client->router=dhcp_option_u32(packet,length,DHCP_OPTION_ROUTER);
		client->lease_seconds=ntohl(dhcp_option_u32(packet,length,DHCP_OPTION_LEASE_TIME));
		if(!client->lease_seconds)client->lease_seconds=DHCP_DEFAULT_LEASE;
		client->event=true;
	}else if(type==DHCP_ACK&&client->state==DHCP_STATE_REQUESTING){
		if(packet->your_address)client->offered_address=packet->your_address;
		value=0;
		client->netmask=dhcp_option_u32(packet,length,DHCP_OPTION_SUBNET_MASK)?:client->netmask;
		client->router=dhcp_option_u32(packet,length,DHCP_OPTION_ROUTER)?:client->router;
		client->lease_seconds=ntohl(dhcp_option_u32(packet,length,DHCP_OPTION_LEASE_TIME));
		if(!client->lease_seconds)client->lease_seconds=DHCP_DEFAULT_LEASE;
		client->event=true;
	}else if(type==DHCP_NAK){
		client->state=DHCP_STATE_INIT;
		client->event=false;
	}
}

static int dhcp_packet_receive(
	net_device*dev,uint16_t protocol,const void*data,size_t length,void*private
){
	const struct iphdr*ip=data;
	const dhcp_udp_header*udp;
	const dhcp_header*packet;
	dhcp_client*client;
	size_t header_length,total,udp_length,dhcp_length;
	(void)protocol;(void)private;
	if(!dev||!data||length<sizeof(*ip))return ENOPROTOOPT;
	if(ip->version!=IPVERSION||ip->ihl<5||
		(size_t)ip->ihl*4>length||ip->protocol!=IPPROTO_UDP)return ENOPROTOOPT;
	header_length=(size_t)ip->ihl*4;
	if(length<header_length+sizeof(*udp))return ENOPROTOOPT;
	total=ntohs(ip->tot_len);
	if(total<header_length+sizeof(*udp)||total>length)return ENOPROTOOPT;
	udp=(const dhcp_udp_header*)((const uint8_t*)data+header_length);
	if(ntohs(udp->destination)!=DHCP_CLIENT_PORT)return ENOPROTOOPT;
	udp_length=ntohs(udp->length);
	if(udp_length<sizeof(*udp)||udp_length>total-header_length)return ENOPROTOOPT;
	packet=(const dhcp_header*)((const uint8_t*)udp+sizeof(*udp));
	dhcp_length=udp_length-sizeof(*udp);
	if(dhcp_length<offsetof(dhcp_header,options)||
		dhcp_length>sizeof(*packet)||packet->operation!=2||
		packet->hardware_type!=ARPHRD_ETHER||packet->hardware_length!=ETH_ALEN||
		ntohl(packet->cookie)!=DHCP_MAGIC_COOKIE)return ENOPROTOOPT;
	spinlock_lock(&dhcp_lock);
	client=dhcp_find_locked(dev);
	if(client&&client->xid==ntohl(packet->xid)&&
		!memcmp(client->hardware,packet->client_hardware,ETH_ALEN))
		dhcp_client_packet(client,packet,dhcp_length);
	spinlock_unlock(&dhcp_lock);
	return client?0:ENOPROTOOPT;
}

static net_packet_handler dhcp_packet_handler={
	.protocol=ETH_P_IP,
	.receive=dhcp_packet_receive,
};

static void dhcp_client_free(dhcp_client*client){
	if(!client)return;
	netdev_put(client->dev);
	free(client);
}

static uint32_t dhcp_classful_mask(uint32_t address){
	uint32_t host=ntohl(address);
	if(IN_CLASSA(host))return htonl(0xff000000U);
	if(IN_CLASSB(host))return htonl(0xffff0000U);
	return htonl(0xffffff00U);
}

static void dhcp_configure(dhcp_client*client){
	ipv4_route_info route;
	uint32_t mask=client->netmask?:dhcp_classful_mask(client->offered_address);
	uint32_t broadcast=htonl(ntohl(client->offered_address)|~ntohl(mask));
	client->netmask=mask;
	if(ipv4_address_set(client->dev,client->offered_address,mask,broadcast)!=0)return;
	memzero(&route,sizeof(route));
	route.ifindex=client->dev->ifindex;
	route.destination=htonl(ntohl(client->offered_address)&ntohl(mask));
	route.netmask=mask;
	route.source=client->offered_address;
	route.flags=RTF_UP;
	(void)ipv4_route_add(&route);
	if(client->router){
		memzero(&route,sizeof(route));
		route.ifindex=client->dev->ifindex;
		route.gateway=client->router;
		route.source=client->offered_address;
		route.netmask=0;
		route.flags=RTF_UP|RTF_GATEWAY;
		(void)ipv4_route_add(&route);
	}
}

static void dhcp_client_step(dhcp_client*client,uint64_t now){
	ipv4_address_info address;
	if(client->state==DHCP_STATE_BOUND){
		if(client->deadline&&now>=client->deadline){
			ipv4_route_info route={
				.ifindex=client->dev->ifindex,
				.destination=htonl(ntohl(client->offered_address)&ntohl(client->netmask)),
				.netmask=client->netmask,.source=client->offered_address,
				.flags=RTF_UP,
			};
			(void)ipv4_route_delete(&route);
			if(client->router){
				memzero(&route,sizeof(route));
				route.ifindex=client->dev->ifindex;
				route.gateway=client->router;
				route.source=client->offered_address;
				route.flags=RTF_UP|RTF_GATEWAY;
				(void)ipv4_route_delete(&route);
			}
			(void)ipv4_address_delete(client->dev,client->offered_address);
			client->state=DHCP_STATE_INIT;
			client->event=false;
		}
		return;
	}
	if(client->state==DHCP_STATE_INIT){
		client->xid=dhcp_new_xid(client->dev,client->hardware);
		client->attempts=1;
		client->deadline=now+DHCP_RETRY_MS;
		client->state=DHCP_STATE_SELECTING;
		(void)dhcp_send(client,DHCP_DISCOVER,0,0);
		return;
	}
	if(client->state==DHCP_STATE_SELECTING){
		if(client->event){
			client->event=false;
			client->attempts=1;
			client->deadline=now+DHCP_RETRY_MS;
			client->state=DHCP_STATE_REQUESTING;
			(void)dhcp_send(client,DHCP_REQUEST,
				client->offered_address,client->server);
		}else if(now>=client->deadline){
			if(client->attempts++<DHCP_MAX_ATTEMPTS){
				client->deadline=now+DHCP_RETRY_MS;
				(void)dhcp_send(client,DHCP_DISCOVER,0,0);
			}else client->state=DHCP_STATE_INIT;
		}
		return;
	}
	if(client->state==DHCP_STATE_REQUESTING){
		if(client->event){
			client->event=false;
			dhcp_configure(client);
			if(ipv4_address_get(client->dev,&address)==0){
				client->state=DHCP_STATE_BOUND;
				client->deadline=now+(uint64_t)client->lease_seconds*1000ULL;
				log_info("%s: DHCP lease %u.%u.%u.%u/%u",
					address.name,(unsigned)(ntohl(address.address)>>24),
					(unsigned)((ntohl(address.address)>>16)&0xff),
					(unsigned)((ntohl(address.address)>>8)&0xff),
					(unsigned)(ntohl(address.address)&0xff),address.prefix_length);
			}
		}else if(now>=client->deadline){
			if(client->attempts++<DHCP_MAX_ATTEMPTS){
				client->deadline=now+DHCP_RETRY_MS;
				(void)dhcp_send(client,DHCP_REQUEST,
					client->offered_address,client->server);
			}else client->state=DHCP_STATE_INIT;
		}
	}
}

static void dhcp_scan(void){
	net_device_info*devices=NULL;
	size_t total=0,written=0;
	dhcp_client*removed=NULL;
	if(netdev_snapshot(NULL,0,NULL,&total)!=0)return;
	if(total&&!(devices=calloc(total,sizeof(*devices))))return;
	if(netdev_snapshot(devices,total,&written,NULL)!=0){free(devices);return;}
	for(size_t i=0;i<written;i++){
		net_device*dev;
		ipv4_address_info address;
		if(devices[i].type!=ARPHRD_ETHER||!(devices[i].flags&NETDEV_F_UP))continue;
		if(!(dev=netdev_get_by_index(devices[i].ifindex))){continue;}
		if(ipv4_address_get(dev,&address)==0){netdev_put(dev);continue;}
		spinlock_lock(&dhcp_lock);
		if(!dhcp_find_locked(dev)){
			dhcp_client*client=zalloc(sizeof(*client));
			if(client){
				net_device_info info;
				if(netdev_get_info(dev,&info)==0){
					client->dev=dev;
					memcpy(client->hardware,info.dev_addr,ETH_ALEN);
					client->state=DHCP_STATE_INIT;
					client->next=dhcp_clients;
					dhcp_clients=client;
					dev=NULL;
				}
				if(client&&client->dev==NULL)free(client);
			}
		}
		spinlock_unlock(&dhcp_lock);
		if(dev)netdev_put(dev);
	}
	spinlock_lock(&dhcp_lock);
	for(dhcp_client**at=&dhcp_clients;*at;){
		bool present=false;
		for(size_t i=0;i<written;i++)if(
			devices[i].ifindex==(*at)->dev->ifindex&&
			devices[i].type==ARPHRD_ETHER&&
			(devices[i].flags&NETDEV_F_UP)){
			present=true;break;
		}
		if(present){
			ipv4_address_info address;
			if((*at)->state!=DHCP_STATE_BOUND||
				ipv4_address_get((*at)->dev,&address)!=0||
				address.address!=(*at)->offered_address)present=false;
		}
		if(present){at=&(*at)->next;continue;}
		dhcp_client*client=*at;
		*at=client->next,client->next=removed;
		removed=client;
	}
	spinlock_unlock(&dhcp_lock);
	while(removed){dhcp_client*client=removed;removed=removed->next;dhcp_client_free(client);}
	free(devices);
}

static int dhcp_worker(void*arg){
	(void)arg;
	for(;;){
		dhcp_scan();
		spinlock_lock(&dhcp_lock);
		for(dhcp_client*client=dhcp_clients;client;client=client->next)
			dhcp_client_step(client,timer_read_milliseconds());
		spinlock_unlock(&dhcp_lock);
		(void)wait_queue_wait_timeout(&dhcp_wait,DHCP_SCAN_MS);
	}
	return 0;
}

void ipv4_dhcp_device_cleanup(net_device*dev){
	dhcp_client**at,*removed=NULL;
	if(!dev)return;
	spinlock_lock(&dhcp_lock);
	for(at=&dhcp_clients;*at;){
		if((*at)->dev!=dev){at=&(*at)->next;continue;}
		dhcp_client*client=*at;
		*at=client->next;
		client->next=removed;
		removed=client;
	}
	spinlock_unlock(&dhcp_lock);
	while(removed){dhcp_client*client=removed;removed=removed->next;dhcp_client_free(client);}
}

static void dhcp_init(void){
	int r=net_packet_handler_register(&dhcp_packet_handler);
	if(r&&r!=EEXIST)log_warn("register DHCP packet handler failed: %s",strerror(r));
	if(!(dhcp_worker_task=task_create_kernel_ex(
		"dhcp-client",dhcp_worker,NULL,TASK_PRIORITY_DEFAULT,false
	))){
		log_warn("create DHCP worker failed: %s",strerror(errno?:ENOMEM));
		return;
	}
	if((r=task_start(dhcp_worker_task))!=0){
		log_warn("start DHCP worker failed: %s",strerror(r));
		task_free(dhcp_worker_task),dhcp_worker_task=NULL;
	}
}
KERNEL_CONSTRUCTOR(dhcp_init);

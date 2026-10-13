/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * DHCPv4 wire packet construction and validation.
 */

#define TAG "dhcp-packet"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>
#include "dhcp.h"

#define DHCP_CLIENT_PORT 68U
#define DHCP_SERVER_PORT 67U
#define DHCP_MAGIC_COOKIE 0x63825363U
#define DHCP_OPTION_PAD 0U
#define DHCP_OPTION_SUBNET_MASK 1U
#define DHCP_OPTION_ROUTER 3U
#define DHCP_OPTION_DNS_SERVER 6U
#define DHCP_OPTION_RENEWAL_TIME 58U
#define DHCP_OPTION_REBINDING_TIME 59U
#define DHCP_OPTION_REQUESTED_IP 50U
#define DHCP_OPTION_LEASE_TIME 51U
#define DHCP_OPTION_MESSAGE_TYPE 53U
#define DHCP_OPTION_SERVER_ID 54U
#define DHCP_OPTION_PARAMETER_LIST 55U
#define DHCP_OPTION_END 255U
#define DHCP_DEFAULT_LEASE 3600U
#define DHCP_MIN_MESSAGE_SIZE 300U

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

static int dhcp_append_option(dhcp_header*packet,size_t*used,uint8_t type,const void*data,size_t length){
	bool invalid;
	invalid=!packet||!used||(!data&&length)||length>255;
	if(!invalid)invalid=*used>sizeof(packet->options)-length-2;
	if(invalid)RET(ENOSPC);
	packet->options[(*used)++]=type;
	packet->options[(*used)++]=(uint8_t)length;
	if(length)memcpy(packet->options+*used,data,length);
	*used+=length;
	return 0;
}

int dhcp_send(const dhcp_action*action,uint8_t message_type){
	static const uint8_t parameters[]={
		DHCP_OPTION_SUBNET_MASK,
		DHCP_OPTION_ROUTER,
		DHCP_OPTION_LEASE_TIME,
		DHCP_OPTION_SERVER_ID,
		DHCP_OPTION_DNS_SERVER,
	};
	uint8_t packet[sizeof(struct iphdr)+sizeof(dhcp_udp_header)+sizeof(dhcp_header)];
	struct iphdr*ip=(struct iphdr*)packet;
	dhcp_udp_header*udp=(dhcp_udp_header*)(packet+sizeof(*ip));
	dhcp_header*dhcp=(dhcp_header*)(packet+sizeof(*ip)+sizeof(*udp));
	net_device_info info;
	size_t options=0,total;
	uint8_t destination[ETH_ALEN];
	uint8_t type=message_type;
	uint32_t value;
	bool renewal;
	bool unicast=false;
	if(unlikely(!action||!action->dev))RET(EINVAL);
	CHKRET(netdev_get_info(action->dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))RET(EAFNOSUPPORT);
	memzero(packet,sizeof(packet));
	ip->version=IPVERSION;
	ip->ihl=sizeof(*ip)/4;
	ip->id=htons((uint16_t)action->xid);
	ip->frag_off=htons(IP_DF);
	ip->ttl=IPDEFTTL;
	ip->protocol=IPPROTO_UDP;
	renewal=action->type==DHCP_ACTION_RENEW||action->type==DHCP_ACTION_REBIND;
	ip->saddr=renewal?action->offered_address:0;
	memset(destination,0xff,sizeof(destination));
	if(action->type==DHCP_ACTION_RENEW&&action->server&&
		ipv4_arp_lookup(action->dev,action->server,destination,NULL)==0){
		ip->daddr=action->server;
		unicast=true;
	}else ip->daddr=htonl(INADDR_BROADCAST);
	udp->source=htons(DHCP_CLIENT_PORT);
	udp->destination=htons(DHCP_SERVER_PORT);
	udp->length=htons((uint16_t)(sizeof(*udp)+sizeof(*dhcp)));
	udp->checksum=0;
	dhcp->operation=1;
	dhcp->hardware_type=ARPHRD_ETHER;
	dhcp->hardware_length=ETH_ALEN;
	dhcp->xid=htonl(action->xid);
	dhcp->flags=htons(unicast?0:0x8000U);
	dhcp->client_address=renewal?action->offered_address:0;
	memcpy(dhcp->client_hardware,action->hardware,ETH_ALEN);
	dhcp->cookie=htonl(DHCP_MAGIC_COOKIE);
	CHKRET(dhcp_append_option(dhcp,&options,DHCP_OPTION_MESSAGE_TYPE,&type,1));
	if(message_type==DHCP_REQUEST&&!renewal){
		value=action->offered_address;
		CHKRET(dhcp_append_option(
			dhcp,&options,DHCP_OPTION_REQUESTED_IP,&value,sizeof(value)
		));
		value=action->server;
		CHKRET(dhcp_append_option(
			dhcp,&options,DHCP_OPTION_SERVER_ID,&value,sizeof(value)
		));
	}
	CHKRET(dhcp_append_option(
		dhcp,&options,DHCP_OPTION_PARAMETER_LIST,parameters,sizeof(parameters)
	));
	dhcp->options[options++]=DHCP_OPTION_END;
	total=sizeof(*ip)+sizeof(*udp)+MAX(offsetof(dhcp_header,options)+options,(size_t)DHCP_MIN_MESSAGE_SIZE);
	ip->tot_len=htons((uint16_t)total);
	ip->check=internet_checksum(ip,sizeof(*ip));
	udp->length=htons((uint16_t)(total-sizeof(*ip)));
	return ethernet_xmit(action->dev,destination,ETH_P_IP,packet,total);
}

static bool dhcp_option_find(
	const dhcp_header*packet,size_t length,uint8_t wanted,
	const uint8_t**value,size_t*value_length
){
	const uint8_t*at=packet->options;
	const uint8_t*end=(const uint8_t*)packet+length;
	const uint8_t*found=NULL;
	size_t found_length=0;
	while(at<end){
		uint8_t type=*at++;
		uint8_t size;
		if(type==DHCP_OPTION_PAD)continue;
		if(type==DHCP_OPTION_END)break;
		if(at>=end)return false;
		size=*at++;
		if((size_t)(end-at)<size)return false;
		if(type==wanted&&!found){
			found=at;
			found_length=size;
		}
		at+=size;
	}
	if(!found)return false;
	if(value)*value=found;
	if(value_length)*value_length=found_length;
	return true;
}

static size_t dhcp_option_addresses(
	const dhcp_header*packet,size_t length,uint8_t type,
	uint32_t*out,size_t capacity
){
	const uint8_t*value;
	size_t value_length,count=0;
	if(!out||!capacity)return 0;
	if(!dhcp_option_find(packet,length,type,&value,&value_length))return 0;
	if(!value_length||(value_length%sizeof(uint32_t))!=0)return 0;
	for(size_t offset=0;offset<value_length&&count<capacity;offset+=sizeof(uint32_t)){
		uint32_t address;
		bool duplicate=false;
		memcpy(&address,value+offset,sizeof(address));
		if(!address)continue;
		for(size_t i=0;i<count;i++)if(out[i]==address){
			duplicate=true;
			break;
		}
		if(!duplicate)out[count++]=address;
	}
	return count;
}

static bool dhcp_lease_parse(const dhcp_header*packet,size_t length,dhcp_lease*lease){
	const uint8_t*value;
	size_t value_length;
	memzero(lease,sizeof(*lease));
	if(!dhcp_option_find(packet,length,DHCP_OPTION_MESSAGE_TYPE,&value,&value_length))return false;
	if(value_length!=1)return false;
	lease->xid=ntohl(packet->xid);
	memcpy(lease->hardware,packet->client_hardware,ETH_ALEN);
	lease->message_type=value[0];
	lease->offered_address=packet->your_address;
	if(dhcp_option_find(packet,length,DHCP_OPTION_SERVER_ID,&value,&value_length)){
		if(value_length!=sizeof(lease->server))return false;
		memcpy(&lease->server,value,sizeof(lease->server));
	}else lease->server=packet->server_address;
	lease->has_netmask=dhcp_option_find(
		packet,length,DHCP_OPTION_SUBNET_MASK,&value,&value_length
	);
	if(lease->has_netmask){
		if(value_length!=sizeof(lease->netmask))return false;
		memcpy(&lease->netmask,value,sizeof(lease->netmask));
	}
	lease->has_router=dhcp_option_find(
		packet,length,DHCP_OPTION_ROUTER,&value,&value_length
	);
	if(lease->has_router){
		if(value_length<sizeof(lease->router)||(value_length%sizeof(uint32_t)))return false;
		memcpy(&lease->router,value,sizeof(lease->router));
	}
	lease->has_dns=dhcp_option_find(
		packet,length,DHCP_OPTION_DNS_SERVER,&value,&value_length
	);
	if(lease->has_dns){
		if(!value_length||(value_length%sizeof(uint32_t)))return false;
		lease->dns_count=dhcp_option_addresses(
			packet,length,DHCP_OPTION_DNS_SERVER,lease->dns,ARRAY_SIZE(lease->dns)
		);
	}
	lease->has_lease=dhcp_option_find(
		packet,length,DHCP_OPTION_LEASE_TIME,&value,&value_length
	);
	if(lease->has_lease){
		if(value_length!=sizeof(lease->lease_seconds))return false;
		memcpy(&lease->lease_seconds,value,sizeof(lease->lease_seconds));
		lease->lease_seconds=ntohl(lease->lease_seconds);
	}
	if(!lease->lease_seconds)lease->lease_seconds=DHCP_DEFAULT_LEASE;
	lease->has_renew=dhcp_option_find(
		packet,length,DHCP_OPTION_RENEWAL_TIME,&value,&value_length
	);
	if(lease->has_renew){
		if(value_length!=sizeof(lease->renew_seconds))return false;
		memcpy(&lease->renew_seconds,value,sizeof(lease->renew_seconds));
		lease->renew_seconds=ntohl(lease->renew_seconds);
	}
	lease->has_rebind=dhcp_option_find(
		packet,length,DHCP_OPTION_REBINDING_TIME,&value,&value_length
	);
	if(lease->has_rebind){
		if(value_length!=sizeof(lease->rebind_seconds))return false;
		memcpy(&lease->rebind_seconds,value,sizeof(lease->rebind_seconds));
		lease->rebind_seconds=ntohl(lease->rebind_seconds);
	}
	return true;
}

static uint32_t dhcp_checksum_add(uint32_t sum,const void*data,size_t length){
	const uint8_t*bytes=data;
	while(length>=2){
		sum+=((uint16_t)bytes[0]<<8)|bytes[1];
		bytes+=2;
		length-=2;
	}
	if(length)sum+=(uint16_t)bytes[0]<<8;
	return sum;
}

static bool dhcp_udp_checksum_valid(const struct iphdr*ip,const void*udp,size_t length){
	uint8_t pseudo[4]={0,IPPROTO_UDP,(uint8_t)(length>>8),(uint8_t)length};
	uint32_t sum=0;
	sum=dhcp_checksum_add(sum,&ip->saddr,sizeof(ip->saddr));
	sum=dhcp_checksum_add(sum,&ip->daddr,sizeof(ip->daddr));
	sum=dhcp_checksum_add(sum,pseudo,sizeof(pseudo));
	sum=dhcp_checksum_add(sum,udp,length);
	while(sum>>16)sum=(sum&0xffffU)+(sum>>16);
	return (uint16_t)sum==0xffffU;
}

static int dhcp_packet_receive(
	net_device*dev,uint16_t protocol,const void*data,size_t length,
	const net_packet_info*packet_info,void*private
){
	struct iphdr ip;
	const dhcp_udp_header*udp;
	const dhcp_header*packet;
	dhcp_lease lease;
	size_t header_length,total,udp_length,dhcp_length;
	bool invalid;
	(void)protocol;
	(void)private;
	if(!dev||!data||length<sizeof(ip))return ENOPROTOOPT;
	invalid=packet_info&&(packet_info->outgoing||packet_info->packet_type==PACKET_OTHERHOST);
	if(packet_info&&packet_info->packet_type==PACKET_MULTICAST)invalid=true;
	if(invalid)return ENOPROTOOPT;
	memcpy(&ip,data,sizeof(ip));
	invalid=ip.version!=IPVERSION||ip.ihl<5||(size_t)ip.ihl*4>length||ip.protocol!=IPPROTO_UDP;
	if(invalid)return ENOPROTOOPT;
	header_length=(size_t)ip.ihl*4;
	if(length<header_length+sizeof(*udp))return ENOPROTOOPT;
	total=ntohs(ip.tot_len);
	if(total<header_length+sizeof(*udp)||total>length)return ENOPROTOOPT;
	if(ntohs(ip.frag_off)&(IP_MF|IP_OFFMASK))return ENOPROTOOPT;
	udp=(const dhcp_udp_header*)((const uint8_t*)data+header_length);
	if(ntohs(udp->source)!=DHCP_SERVER_PORT||ntohs(udp->destination)!=DHCP_CLIENT_PORT)return ENOPROTOOPT;
	udp_length=ntohs(udp->length);
	if(udp_length<sizeof(*udp)||udp_length!=total-header_length)return ENOPROTOOPT;
	packet=(const dhcp_header*)((const uint8_t*)udp+sizeof(*udp));
	dhcp_length=udp_length-sizeof(*udp);
	invalid=dhcp_length<offsetof(dhcp_header,options)||dhcp_length>sizeof(*packet);
	invalid=invalid||packet->operation!=2||packet->hardware_type!=ARPHRD_ETHER;
	invalid=invalid||packet->hardware_length!=ETH_ALEN||ntohl(packet->cookie)!=DHCP_MAGIC_COOKIE;
	if(invalid)return ENOPROTOOPT;
	if(internet_checksum(data,header_length)!=0)return ENOPROTOOPT;
	if(udp->checksum&&!dhcp_udp_checksum_valid(&ip,udp,udp_length))return ENOPROTOOPT;
	invalid=!ip.saddr;
	if(ip.daddr!=htonl(INADDR_BROADCAST)&&ip.daddr!=packet->your_address&&!ipv4_address_on_device(dev,ip.daddr))invalid=true;
	if(invalid)return ENOPROTOOPT;
	if(!dhcp_lease_parse(packet,dhcp_length,&lease))return ENOPROTOOPT;
	return dhcp_client_receive(dev,&lease)?0:ENOPROTOOPT;
}

static net_packet_handler dhcp_packet_handler={
	.protocol=ETH_P_IP,
	.receive=dhcp_packet_receive,
};

int dhcp_packet_register(void){
	return net_packet_handler_register(&dhcp_packet_handler);
}

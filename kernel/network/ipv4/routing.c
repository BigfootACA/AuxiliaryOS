/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv4 route management and packet output.
 */

#define TAG "ipv4-routing"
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
#include<net/route.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/udp.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/random.h>
#include "ipv4-private.h"

static bool ipv4_gateway_reachable(net_device*dev,uint32_t gateway){
	ipv4_address_entry*address;
	bool reachable=false;
	spinlock_lock(&ipv4_config_lock);
	address=ipv4_address_for_target_locked(dev,gateway);
	if(address&&address->address!=gateway&&address->broadcast!=gateway)
		reachable=true;
	spinlock_unlock(&ipv4_config_lock);
	return reachable;
}

static int ipv4_route_store(const ipv4_route_info*route,uint64_t owner){
	ipv4_route_entry*entry,*allocated;
	net_device*dev;
	net_device_info device_info;
	bool normalized;
	if(unlikely(!route||(!route->netmask&&route->destination)))RET(EINVAL);
	if(unlikely(!ipv4_mask_valid(route->netmask,NULL)))RET(EINVAL);
	if(unlikely(!(route->flags&RTF_UP)))RET(EINVAL);
	normalized=route->destination==htonl(ntohl(route->destination)&ntohl(route->netmask));
	if(unlikely(!normalized))RET(EINVAL);
	if(unlikely((route->flags&RTF_HOST)&&route->netmask!=htonl(UINT32_MAX)))RET(EINVAL);
	if(unlikely((route->flags&RTF_GATEWAY)?!route->gateway:route->gateway!=0))RET(EINVAL);
	if(route->ifindex)dev=netdev_get_by_index(route->ifindex);
	else if(route->name[0])dev=netdev_get_by_name(route->name);
	else dev=ipv4_route_infer_device(
		route->gateway?:route->destination,has_bit(route->flags,RTF_REJECT)
	);
	if(unlikely(!dev))return errno?:ENODEV;
	if(unlikely(netdev_get_info(dev,&device_info)!=0)){
		int r=errno?:ENODEV;
		netdev_put(dev);
		return SETERR(r);
	}
	if(route->source&&!ipv4_address_on_device(dev,route->source)){
		netdev_put(dev);
		RET(EADDRNOTAVAIL);
	}
	if((route->flags&RTF_GATEWAY)&&!ipv4_gateway_reachable(dev,route->gateway)){
		netdev_put(dev);
		RET(ENETUNREACH);
	}
	if(route->mtu&&(route->mtu<68U||route->mtu>device_info.mtu)){
		netdev_put(dev);
		RET(EINVAL);
	}
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated)){
		netdev_put(dev);
		RET(ENOMEM);
	}
	allocated->dev=dev;
	allocated->destination=route->destination;
	allocated->gateway=route->gateway;
	allocated->netmask=route->netmask;
	allocated->source=route->source;
	allocated->metric=route->metric;
	allocated->priority=route->priority;
	allocated->mtu=route->mtu;
	allocated->flags=route->flags;
	allocated->owner=owner;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_routes;entry;entry=entry->next)
		if(ipv4_route_add_same(entry,allocated))break;
	if(entry){
		spinlock_unlock(&ipv4_config_lock);
		netdev_put(dev);
		free(allocated);
		RET(EEXIST);
	}
	if(ipv4_route_count>=IPV4_ROUTE_MAX){
		spinlock_unlock(&ipv4_config_lock);
		netdev_put(dev);
		free(allocated);
		RET(ENOSPC);
	}
	allocated->next=ipv4_routes;
	ipv4_routes=allocated;
	ipv4_route_count++;
	spinlock_unlock(&ipv4_config_lock);
	return 0;
}

int ipv4_route_add(const ipv4_route_info*route){
	return ipv4_route_store(route,0);
}

int ipv4_route_add_owned(const ipv4_route_info*route,uint64_t owner){
	if(unlikely(!owner))RET(EINVAL);
	return ipv4_route_store(route,owner);
}

static int ipv4_route_remove(
	const ipv4_route_info*route,uint64_t owner,bool check_owner
){
	ipv4_route_entry**at,*entry;
	bool normalized;
	if(unlikely(!route))RET(EINVAL);
	normalized=route->destination==htonl(ntohl(route->destination)&ntohl(route->netmask));
	if(unlikely(!ipv4_mask_valid(route->netmask,NULL)||!normalized))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(at=&ipv4_routes;*at;at=&(*at)->next)
		if(ipv4_route_delete_matches(*at,route)&&(!check_owner||(*at)->owner==owner))break;
	if(!*at){
		spinlock_unlock(&ipv4_config_lock);
		RET(ESRCH);
	}
	entry=*at;
	*at=entry->next;
	ipv4_route_count--;
	spinlock_unlock(&ipv4_config_lock);
	netdev_put(entry->dev);
	free(entry);
	return 0;
}

int ipv4_route_delete(const ipv4_route_info*route){
	return ipv4_route_remove(route,0,false);
}

int ipv4_route_delete_owned(const ipv4_route_info*route,uint64_t owner){
	if(unlikely(!owner))RET(EINVAL);
	return ipv4_route_remove(route,owner,true);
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
	info->priority=entry->priority;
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

static int ipv4_route_lookup_info(
	uint32_t destination,uint32_t bound_ifindex,bool dont_route,
	ipv4_route_result*result,ipv4_route_info*info
){
	ipv4_address_entry*address,*selected_address=NULL;
	ipv4_route_entry*route,*selected_route=NULL;
	net_device*loopback=NULL;
	uint8_t best_prefix=0,prefix;
	uint32_t best_metric=UINT32_MAX;
	bool limited_broadcast=destination==htonl(INADDR_BROADCAST);
	if(unlikely(!result))RET(EINVAL);
	memzero(result,sizeof(*result));
	spinlock_lock(&ipv4_config_lock);
	for(address=ipv4_addresses;address;address=address->next){
		if(address->address==destination){
			bool match=!bound_ifindex||bound_ifindex==address->dev->ifindex;
			if(!match&&!loopback)loopback=netdev_get_loopback();
			if(match||(loopback&&bound_ifindex==loopback->ifindex)){
				selected_address=address;
				selected_route=NULL;
				best_prefix=32;
				best_metric=0;
				break;
			}
		}
		if(bound_ifindex&&address->dev->ifindex!=bound_ifindex)continue;
		if(limited_broadcast&&!bound_ifindex&&address->dev->type==ARPHRD_LOOPBACK)continue;
		if(!limited_broadcast){
			uint32_t destination_network=ntohl(destination)&ntohl(address->netmask);
			uint32_t address_network=ntohl(address->address)&ntohl(address->netmask);
			if(destination_network!=address_network)continue;
		}
		prefix=limited_broadcast?0:
			ipv4_prefix_length(address->netmask);
		if(
			!selected_address||prefix>best_prefix||
			(prefix==best_prefix&&address->dev->ifindex<selected_address->dev->ifindex)
		){
			selected_address=address;
			selected_route=NULL;
			best_prefix=prefix;
			best_metric=limited_broadcast?UINT32_MAX:0;
		}
	}
	for(route=ipv4_routes;route;route=route->next){
		bool better;
		if(!(route->flags&RTF_UP))continue;
		if(dont_route&&(route->flags&RTF_GATEWAY))continue;
		if(bound_ifindex&&route->dev->ifindex!=bound_ifindex)continue;
		if((ntohl(destination)&ntohl(route->netmask))!=ntohl(route->destination))
			continue;
		prefix=ipv4_prefix_length(route->netmask);
		better=route->metric<best_metric;
		if(!prefix&&selected_route&&!((route->flags|selected_route->flags)&RTF_REJECT))
			better=netdev_default_route_better(route->metric,route->priority,
				route->dev->ifindex,best_metric,selected_route->priority,
				selected_route->dev->ifindex);
		if((selected_address||selected_route)&&
		   (prefix<best_prefix||(prefix==best_prefix&&!better)))continue;
		if(!prefix&&!(route->flags&RTF_REJECT)){
			if(!netdev_default_route_up(route->dev))continue;
			for(address=ipv4_addresses;address;address=address->next)
				if(address->dev==route->dev&&
				   (!route->source||route->source==address->address))break;
			if(!address)continue;
		}
		selected_route=route;
		selected_address=NULL;
		best_prefix=prefix;
		best_metric=route->metric;
	}
	if(selected_address&&selected_address->address==destination&&!loopback)
		loopback=netdev_get_loopback();
	if(
		selected_address&&selected_address->address==destination&&
		loopback&&(!bound_ifindex||bound_ifindex==loopback->ifindex||
		bound_ifindex==selected_address->dev->ifindex)
	){
		result->device=loopback;
		loopback=NULL;
		result->source=destination;
		result->next_hop=destination;
		result->flags=RTF_UP;
	}else if(selected_address){
		result->device=netdev_get(selected_address->dev);
		result->source=selected_address->address;
		result->next_hop=destination;
		result->flags=RTF_UP;
	}else if(selected_route){
		if(selected_route->flags&RTF_REJECT){
			spinlock_unlock(&ipv4_config_lock);
			if(loopback)netdev_put(loopback);
			RET(EHOSTUNREACH);
		}
		result->device=netdev_get(selected_route->dev);
		result->source=selected_route->source;
		result->next_hop=(selected_route->flags&RTF_GATEWAY)?
			selected_route->gateway:destination;
		result->mtu=selected_route->mtu;
		result->flags=selected_route->flags;
		if(!result->source){
			address=ipv4_address_for_target_locked(
				selected_route->dev,result->next_hop
			);
			if(!address)for(address=ipv4_addresses;address;address=address->next)
				if(address->dev==selected_route->dev)break;
			if(address)result->source=address->address;
		}
	}
	if(info&&result->device){
		if(selected_route)ipv4_route_fill(selected_route,info);
		else{
			memzero(info,sizeof(*info));
			info->netmask=selected_address->netmask;
			if(selected_address->address==destination)info->netmask=UINT32_MAX;
			info->destination=destination&info->netmask;
		}
		info->ifindex=result->device->ifindex;
		info->source=result->source;
		info->flags=result->flags;
	}
	spinlock_unlock(&ipv4_config_lock);
	if(loopback)netdev_put(loopback);
	if (!result->device && limited_broadcast && bound_ifindex) {
		result->device = netdev_get_by_index(bound_ifindex);
		result->next_hop = destination;
		result->flags = RTF_UP;
	}
	if(!result->device)RET(ENETUNREACH);
	if (!result->source && !(limited_broadcast && bound_ifindex)) {
		netdev_put(result->device);
		result->device=NULL;
		RET(EADDRNOTAVAIL);
	}
	return 0;
}

int ipv4_route_lookup(uint32_t destination,uint32_t bound_ifindex,
	bool dont_route,ipv4_route_result*result){
	return ipv4_route_lookup_info(destination,bound_ifindex,dont_route,result,NULL);
}

int ipv4_route_query(uint32_t destination,uint32_t bound_ifindex,
	ipv4_route_info*info){
	ipv4_route_result result;
	CHKRET(ipv4_route_lookup_info(destination,bound_ifindex,false,&result,info));
	netdev_put(result.device);
	return 0;
}

bool ipv4_source_on_device(net_device*dev,uint32_t source){
	net_device_info info;
	if(ipv4_address_on_device(dev,source))return true;
	return dev&&netdev_get_info(dev,&info)==0&&info.type==ARPHRD_LOOPBACK&&
		ipv4_address_is_local(source);
}

int ipv4_route_resolve(
	uint32_t destination,uint32_t bound_ifindex,
	net_device**device,uint32_t*source,uint32_t*next_hop
){
	ipv4_route_result result;
	if(unlikely(!device||!source||!next_hop))RET(EINVAL);
	CHKRET(ipv4_route_lookup(destination,bound_ifindex,false,&result));
	*device=result.device;
	*source=result.source;
	*next_hop=result.next_hop;
	return 0;
}

bool ipv4_destination_unicast_local(uint32_t destination){
	ipv4_address_entry*entry;
	bool local=false;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry&&!local;entry=entry->next)
		local=entry->address==destination;
	spinlock_unlock(&ipv4_config_lock);
	return local;
}

bool ipv4_destination_broadcast(
	net_device*dev,uint32_t destination
){
	ipv4_address_entry*entry;
	bool broadcast=destination==htonl(INADDR_BROADCAST);
	if(!dev)return broadcast;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry&&!broadcast;entry=entry->next)
		broadcast=entry->dev==dev&&entry->broadcast==destination;
	spinlock_unlock(&ipv4_config_lock);
	return broadcast;
}

uint32_t ipv4_device_primary_address(net_device*dev){
	ipv4_address_entry*entry;
	uint32_t address=0;
	if(!dev)return 0;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)if(entry->dev==dev){
		address=entry->address;
		break;
	}
	spinlock_unlock(&ipv4_config_lock);
	return address;
}

bool ipv4_destination_input_local(
	net_device*dev,uint32_t destination
){
	net_device_info info;
	if(ipv4_destination_unicast_local(destination)||ipv4_destination_broadcast(dev,destination))return true;
	return dev&&netdev_get_info(dev,&info)==0&&info.type==ARPHRD_LOOPBACK&&
		(ntohl(destination)&0xff000000U)==0x7f000000U;
}

int ipv4_link_output(
	net_device*dev,uint32_t source,uint32_t destination,uint32_t next_hop,
	const void*packet,size_t length,bool nonblock,bool multicast_loop
){
	net_device_info info;
	uint8_t hardware[ETH_ALEN];
	int r;
	static const uint8_t broadcast[ETH_ALEN]={
		0xff,0xff,0xff,0xff,0xff,0xff,
	};
	(void)nonblock;
	CHKRET(netdev_get_info(dev,&info));
	if(info.type==ARPHRD_LOOPBACK||ipv4_destination_unicast_local(destination)){
		if(
			info.type==ARPHRD_LOOPBACK&&IN_MULTICAST(ntohl(destination))&&
			!multicast_loop
		)return 0;
		net_device*loopback=info.type==ARPHRD_LOOPBACK?
			netdev_get(dev):netdev_get_loopback();
		if(!loopback)return errno?:ENODEV;
		r=netdev_xmit(loopback,packet,length);
		netdev_put(loopback);
		if(r==EHOSTUNREACH&&IN_MULTICAST(ntohl(destination)))r=0;
		return r;
	}
	if(info.type==ARPHRD_NONE&&(info.flags&NETDEV_F_POINTOPOINT))
		return netdev_xmit_protocol(dev,ETH_P_IP,packet,length);
	if(info.type!=ARPHRD_ETHER)RET(EAFNOSUPPORT);
	if(ipv4_destination_broadcast(dev,destination))
		memcpy(hardware,broadcast,ETH_ALEN);
	else if(IN_MULTICAST(ntohl(destination))){
		uint32_t host=ntohl(destination);
		hardware[0]=0x01;
		hardware[1]=0x00;
		hardware[2]=0x5e;
		hardware[3]=(uint8_t)((host>>16)&0x7f);
		hardware[4]=(uint8_t)(host>>8);
		hardware[5]=(uint8_t)host;
	}else{
		if(info.flags&NETDEV_F_NOARP){
			r=ipv4_arp_lookup(dev,next_hop,hardware,NULL);
			if(r)return SETERR(EHOSTUNREACH);
		}else{
			r=ipv4_arp_resolve(dev,source,next_hop,hardware,true);
			if(r==EAGAIN){
				r=ipv4_arp_queue_packet(
					dev,source,next_hop,packet,length
				);
				if(!r)return 0;
				if(r!=EALREADY)return r;
				CHKRET(ipv4_arp_resolve(
					dev,source,next_hop,hardware,true
				));
			}else if(r)return r;
		}
	}
	r=ethernet_xmit(dev,hardware,ETH_P_IP,packet,length);
	if(!r&&multicast_loop&&IN_MULTICAST(ntohl(destination))){
		net_packet_info packet_info={
			.packet_type=PACKET_LOOPBACK,
			.outgoing=false,
		};
		(void)netdev_receive_info(dev,ETH_P_IP,packet,length,&packet_info);
	}
	return r;
}

static int ipv4_output_parameters(
	uint8_t protocol,uint32_t source,uint32_t destination,
	const void*payload,size_t length,uint8_t ttl,uint32_t bound_ifindex,
	bool nonblock,bool allow_broadcast,bool dont_route,bool multicast_loop,
	uint8_t tos,uint8_t pmtudisc,bool output_options
){
	ipv4_route_result route;
	net_device*dev;
	net_device_info info;
	struct iphdr*header;
	uint8_t*packet;
	size_t total,mtu,fragment_payload,offset;
	uint16_t identification;
	bool fragmentation_allowed,dont_fragment;
	bool dhcp_bootstrap;
	int r;
	if(unlikely((!payload&&length)||!destination))RET(EDESTADDRREQ);
	if(unlikely(length>UINT16_MAX-IPV4_HEADER_LENGTH))RET(EMSGSIZE);
	CHKRET(ipv4_route_lookup(destination,bound_ifindex,dont_route,&route));
	dev=route.device;
	if(ipv4_destination_broadcast(dev,destination)&&!allow_broadcast){
		r=EACCES;
		goto done;
	}
	dhcp_bootstrap=!source&&destination==htonl(INADDR_BROADCAST)&&
		bound_ifindex&&protocol==IPPROTO_UDP&&length>=sizeof(struct udphdr)&&
		ntohs(((const struct udphdr*)payload)->source)==68&&
		ntohs(((const struct udphdr*)payload)->dest)==67;
	if(!source)source=route.source;
	if(!ipv4_source_on_device(dev,source)&&!dhcp_bootstrap){
		r=EADDRNOTAVAIL;
		goto done;
	}
	if(unlikely((r=netdev_get_info(dev,&info))!=0))goto done;
	total=IPV4_HEADER_LENGTH+length;
	mtu=route.mtu?MIN((size_t)route.mtu,(size_t)info.mtu):info.mtu;
	/* Match Linux IP_MTU_DISCOVER semantics for the selected path MTU. */
	dont_fragment=!output_options||(
		pmtudisc==IP_PMTUDISC_DO||pmtudisc==IP_PMTUDISC_PROBE||
		(pmtudisc==IP_PMTUDISC_WANT&&total<=mtu)
	);
	fragmentation_allowed=!output_options||!dont_fragment;
	if(total>mtu){
		if(!fragmentation_allowed){
			r=EMSGSIZE;
			goto done;
		}
		if(mtu<=IPV4_HEADER_LENGTH+7U){
			r=EMSGSIZE;
			goto done;
		}
		fragment_payload=(mtu-IPV4_HEADER_LENGTH)&~7U;
		if(!fragment_payload){
			r=EMSGSIZE;
			goto done;
		}
		identification = htons((uint16_t)net_random_u32());
		for(offset=0;offset<length;){
			size_t fragment_length=MIN(length-offset,fragment_payload);
			bool more=offset+fragment_length<length;
			if(more)fragment_length&=~7U;
			if(!fragment_length){
				r=EMSGSIZE;
				break;
			}
			total=IPV4_HEADER_LENGTH+fragment_length;
			packet=zalloc(total);
			if(unlikely(!packet)){
				r=ENOMEM;
				break;
			}
			header=(struct iphdr*)packet;
			header->version=IPVERSION;
			header->ihl=IPV4_HEADER_LENGTH/4;
			header->tos=tos;
			header->tot_len=htons((uint16_t)total);
			header->id=identification;
			header->frag_off=htons((uint16_t)(offset/8U)|(more?IP_MF:0));
			header->ttl=ttl?:IPDEFTTL;
			header->protocol=protocol;
			header->saddr=source;
			header->daddr=destination;
			memcpy(packet+IPV4_HEADER_LENGTH,payload+offset,fragment_length);
			header->check=internet_checksum(header,IPV4_HEADER_LENGTH);
			r=ipv4_link_output(
				dev,source,destination,route.next_hop,packet,total,
				nonblock,multicast_loop
			);
			free(packet);
			if(r)break;
			offset+=fragment_length;
		}
		goto done;
	}
	packet=zalloc(total);
	if(unlikely(!packet)){
		r=ENOMEM;
		goto done;
	}
	header=(struct iphdr*)packet;
	header->version=IPVERSION;
	header->ihl=IPV4_HEADER_LENGTH/4;
	header->tos=tos;
	header->tot_len=htons((uint16_t)total);
	header->id = dont_fragment ? 0 : htons((uint16_t)net_random_u32());
	header->frag_off=htons(dont_fragment?IP_DF:0);
	header->ttl=ttl?:IPDEFTTL;
	header->protocol=protocol;
	header->saddr=source;
	header->daddr=destination;
	header->check=internet_checksum(header,IPV4_HEADER_LENGTH);
	if(length)memcpy(packet+IPV4_HEADER_LENGTH,payload,length);
	r=ipv4_link_output(
		dev,source,destination,route.next_hop,packet,total,nonblock,multicast_loop
	);
	free(packet);
	done:
	netdev_put(dev);
	if(r)return SETERR(r);
	return 0;
}

int ipv4_output_ex_loop(
	uint8_t protocol,uint32_t source,uint32_t destination,
	const void*payload,size_t length,uint8_t ttl,uint32_t bound_ifindex,
	bool nonblock,bool allow_broadcast,bool dont_route,bool multicast_loop
){
	return ipv4_output_parameters(
		protocol,source,destination,payload,length,ttl,bound_ifindex,
		nonblock,allow_broadcast,dont_route,multicast_loop,0,
		IP_PMTUDISC_WANT,false
	);
}

int ipv4_output_flow_loop(
	const inet_flow*flow,uint8_t protocol,const void*payload,size_t length,
	uint8_t ttl,bool nonblock,bool allow_broadcast,bool dont_route,
	bool multicast_loop
){
	if(unlikely(!flow))RET(EINVAL);
	return ipv4_output_parameters(
		protocol,flow->local.address.addr.v4,flow->remote.address.addr.v4,
		payload,length,ttl,flow->local.ifindex,nonblock,allow_broadcast,
		dont_route,multicast_loop,flow->tos,flow->pmtudisc,
		flow->output_options
	);
}

int ipv4_output_ex(
	uint8_t protocol,uint32_t source,uint32_t destination,
	const void*payload,size_t length,uint8_t ttl,uint32_t bound_ifindex,
	bool nonblock,bool allow_broadcast,bool dont_route
){
	return ipv4_output_ex_loop(
		protocol,source,destination,payload,length,ttl,bound_ifindex,
		nonblock,allow_broadcast,dont_route,true
	);
}

int ipv4_output(
	uint8_t protocol,uint32_t source,uint32_t destination,
	const void*payload,size_t length,uint8_t ttl,uint32_t bound_ifindex,
	bool nonblock
){
	return ipv4_output_ex(
		protocol,source,destination,payload,length,ttl,bound_ifindex,
		nonblock,true,false
	);
}

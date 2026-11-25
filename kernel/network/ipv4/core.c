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
#include<kernel/core/atomic.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/masquerade.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/poll.h>
#include "ipv4-private.h"

spinlock ipv4_config_lock=spinlock_initiator;
ipv4_address_entry*ipv4_addresses;
ipv4_route_entry*ipv4_routes;
size_t ipv4_address_count;
size_t ipv4_route_count;
spinlock ipv4_fragment_lock=spinlock_initiator;
ipv4_fragment_queue*ipv4_fragments;
size_t ipv4_fragment_queue_count;
size_t ipv4_fragment_count;
size_t ipv4_fragment_memory;

static netdev_unregister_notifier ipv4_unregister_notifier={
	.notify=ipv4_device_cleanup,
};

int ipv4_cleanup_register(void){
	return netdev_register_unregister_notifier(&ipv4_unregister_notifier);
}

uint16_t internet_checksum(const void*data,size_t length){
	return inet_checksum_finish(inet_checksum_partial(data,length,0));
}

bool ipv4_mask_valid(uint32_t netmask,uint8_t*prefix){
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
	uint8_t prefix;
	/* RFC 3021 point-to-point prefixes have no broadcast address. */
	if(ipv4_mask_valid(netmask,&prefix)&&prefix>=31)return 0;
	return htonl(ntohl(address)|~ntohl(netmask));
}

uint8_t ipv4_prefix_length(uint32_t netmask){
	uint8_t prefix=0;
	(void)ipv4_mask_valid(netmask,&prefix);
	return prefix;
}

void ipv4_address_fill(
	const ipv4_address_entry*entry,ipv4_address_info*info
){
	net_device_info device;
	memzero(info,sizeof(*info));
	if(netdev_get_info(entry->dev,&device)==0){
		strlcpy(info->name,device.name,sizeof(info->name));
		info->ifindex=device.ifindex;
	}
	info->address=entry->address;
	info->destination=entry->destination;
	info->netmask=entry->netmask;
	info->broadcast=entry->broadcast;
	info->prefix_length=ipv4_prefix_length(entry->netmask);
}

static int ipv4_address_store(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast,
	uint64_t owner,bool exclusive
){
	ipv4_address_entry*entry,*allocated=NULL;
	ipv4_address_entry**tail;
	if(unlikely(!dev||!address))RET(EINVAL);
	if(!netmask)netmask=ipv4_default_mask(address);
	if(unlikely(!ipv4_mask_valid(netmask,NULL)))RET(EINVAL);
	if(!broadcast)broadcast=ipv4_broadcast_value(address,netmask);
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated))RET(ENOMEM);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&entry->address==address)break;
	if(entry&&exclusive){
		spinlock_unlock(&ipv4_config_lock);
		free(allocated);
		RET(EEXIST);
	}
	if(!entry){
		if(ipv4_address_count>=IPV4_ADDRESS_MAX){
			spinlock_unlock(&ipv4_config_lock);
			free(allocated);
			RET(ENOSPC);
		}
		entry=allocated;
		allocated=NULL;
		entry->dev=netdev_get(dev);
		for(tail=&ipv4_addresses;*tail;tail=&(*tail)->next);
		*tail=entry;
		ipv4_address_count++;
	}
	entry->address=address;
	entry->destination=address;
	entry->netmask=netmask;
	entry->broadcast=broadcast;
	entry->owner=owner;
	spinlock_unlock(&ipv4_config_lock);
	free(allocated);
	return 0;
}

int ipv4_address_set(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast
){
	return ipv4_address_update_primary(dev,address,netmask,broadcast);
}

int ipv4_address_add(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast
){
	return ipv4_address_store(dev,address,netmask,broadcast,0,true);
}

int ipv4_address_update_primary(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast
){
	ipv4_address_entry*entry,*duplicate;
	uint32_t old_address,old_mask;
	if(unlikely(!dev||!address))RET(EINVAL);
	if(!netmask)netmask=ipv4_default_mask(address);
	if(unlikely(!ipv4_mask_valid(netmask,NULL)))RET(EINVAL);
	if(!broadcast)broadcast=ipv4_broadcast_value(address,netmask);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)
		if(entry->dev==dev)break;
	if(!entry){
		spinlock_unlock(&ipv4_config_lock);
		return ipv4_address_store(dev,address,netmask,broadcast,0,false);
	}
	for(duplicate=ipv4_addresses;duplicate;duplicate=duplicate->next)
		if(duplicate!=entry&&duplicate->dev==dev&&duplicate->address==address)break;
	if(duplicate){
		spinlock_unlock(&ipv4_config_lock);
		RET(EEXIST);
	}
	old_address=entry->address;
	old_mask=entry->netmask;
	entry->address=address;
	if(entry->destination==old_address)entry->destination=address;
	entry->netmask=netmask;
	entry->broadcast=broadcast;
	entry->owner=0;
	spinlock_unlock(&ipv4_config_lock);
	if(old_address!=address||old_mask!=netmask)
		ipv4_masquerade_address_removed(dev,old_address);
	return 0;
}

int ipv4_address_update_destination(net_device*dev,uint32_t destination){
	ipv4_address_entry*entry;
	if(unlikely(!dev||!destination))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)
		if(entry->dev==dev)break;
	if(!entry){
		spinlock_unlock(&ipv4_config_lock);
		RET(EADDRNOTAVAIL);
	}
	entry->destination=destination;
	spinlock_unlock(&ipv4_config_lock);
	return 0;
}

int ipv4_address_claim(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast,
	uint64_t owner
){
	if(unlikely(!owner))RET(EINVAL);
	return ipv4_address_store(dev,address,netmask,broadcast,owner,true);
}

int ipv4_address_update_owned(
	net_device*dev,uint32_t address,uint32_t netmask,uint32_t broadcast,
	uint64_t owner
){
	ipv4_address_entry*entry;
	bool mask_changed;
	if(unlikely(!dev||!address||!owner))RET(EINVAL);
	if(!netmask)netmask=ipv4_default_mask(address);
	if(unlikely(!ipv4_mask_valid(netmask,NULL)))RET(EINVAL);
	if(!broadcast)broadcast=ipv4_broadcast_value(address,netmask);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&entry->address==address)break;
	if(!entry){
		spinlock_unlock(&ipv4_config_lock);
		RET(EADDRNOTAVAIL);
	}
	if(entry->owner!=owner){
		spinlock_unlock(&ipv4_config_lock);
		RET(EPERM);
	}
	mask_changed=entry->netmask!=netmask;
	entry->netmask=netmask;
	entry->broadcast=broadcast;
	spinlock_unlock(&ipv4_config_lock);
	if(mask_changed)ipv4_masquerade_address_removed(dev,address);
	return 0;
}

static int ipv4_address_remove(
	net_device*dev,uint32_t address,uint64_t owner,bool check_owner
){
	ipv4_address_entry**at,*entry;
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(at=&ipv4_addresses;*at;at=&(*at)->next)
		if((*at)->dev==dev&&(!address||(*at)->address==address)&&(!check_owner||(*at)->owner==owner))break;
	if(!*at){
		spinlock_unlock(&ipv4_config_lock);
		RET(EADDRNOTAVAIL);
	}
	entry=*at;
	*at=entry->next;
	ipv4_address_count--;
	spinlock_unlock(&ipv4_config_lock);
	ipv4_masquerade_address_removed(dev,entry->address);
	netdev_put(entry->dev);
	free(entry);
	return 0;
}

int ipv4_address_delete(net_device*dev,uint32_t address){
	return ipv4_address_remove(dev,address,0,false);
}

int ipv4_address_delete_owned(
	net_device*dev,uint32_t address,uint64_t owner
){
	if(unlikely(!owner))RET(EINVAL);
	return ipv4_address_remove(dev,address,owner,true);
}

int ipv4_address_get(net_device*dev,ipv4_address_info*info){
	ipv4_address_entry*entry;
	if(unlikely(!dev||!info))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)if(entry->dev==dev)break;
	if(entry)ipv4_address_fill(entry,info);
	spinlock_unlock(&ipv4_config_lock);
	if(entry)return 0;
	return SETERR(EADDRNOTAVAIL);
}

int ipv4_address_get_exact(
	net_device*dev,uint32_t address,ipv4_address_info*info
){
	ipv4_address_entry*entry;
	if(unlikely(!dev||!address||!info))RET(EINVAL);
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&entry->address==address)break;
	if(entry)ipv4_address_fill(entry,info);
	spinlock_unlock(&ipv4_config_lock);
	if(entry)return 0;
	return SETERR(EADDRNOTAVAIL);
}

bool ipv4_address_is_local(uint32_t address){
	ipv4_address_entry*entry;
	bool found=false;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)if(entry->address==address){
		found=true;
		break;
	}
	spinlock_unlock(&ipv4_config_lock);
	return found;
}

bool ipv4_address_usable(uint32_t address,unsigned prefix){
	uint32_t host=ntohl(address),mask,network,broadcast;
	if(!prefix||prefix>32||!host||host==UINT32_MAX||(host>>24)==0||
	   (host>>24)==127||(host>>28)>=0xeU)return false;
	mask=prefix==32?UINT32_MAX:UINT32_MAX<<(32-prefix);
	network=host&mask;
	broadcast=network|~mask;
	/* RFC 3021 pairs and a single-address /32 have no reserved hosts. */
	if(prefix>=31)return true;
	return host!=network&&host!=broadcast;
}

bool ipv4_address_on_device(net_device*dev,uint32_t address){
	ipv4_address_entry*entry;
	bool found=false;
	if(!dev)return false;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)if(entry->dev==dev&&entry->address==address){
		found=true;
		break;
	}
	spinlock_unlock(&ipv4_config_lock);
	return found;
}

bool ipv4_address_owned(
	net_device*dev,uint32_t address,uint64_t owner
){
	ipv4_address_entry*entry;
	bool found=false;
	if(!dev||!address||!owner)return false;
	spinlock_lock(&ipv4_config_lock);
	for(entry=ipv4_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&entry->address==address&&entry->owner==owner){
			found=true;
			break;
		}
	spinlock_unlock(&ipv4_config_lock);
	return found;
}

void ipv4_device_cleanup(net_device*dev){
	ipv4_address_entry**address_at,*address,*addresses=NULL;
	ipv4_route_entry**route_at,*route,*routes=NULL;
	if(!dev)return;
	ipv4_masquerade_device_removed(dev);
	ipv4_fragment_device_cleanup(dev);
	spinlock_lock(&ipv4_config_lock);
	for(address_at=&ipv4_addresses;*address_at;){
		if((*address_at)->dev!=dev){
			address_at=&(*address_at)->next;
			continue;
		}
		address=*address_at;
		*address_at=address->next;
		address->next=addresses;
		addresses=address;
		ipv4_address_count--;
	}
	for(route_at=&ipv4_routes;*route_at;){
		if((*route_at)->dev!=dev){
			route_at=&(*route_at)->next;
			continue;
		}
		route=*route_at;
		*route_at=route->next;
		route->next=routes;
		routes=route;
		ipv4_route_count--;
	}
	spinlock_unlock(&ipv4_config_lock);
	while(addresses){
		address=addresses;
		addresses=address->next;
		netdev_put(address->dev);
		free(address);
	}
	while(routes){
		route=routes;
		routes=route->next;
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

static bool ipv4_route_device_matches(
	const ipv4_route_entry*entry,const ipv4_route_info*route
){
	if(route->ifindex)return entry->dev->ifindex==route->ifindex;
	if(route->name[0]){
		net_device_info info;
		return netdev_get_info(entry->dev,&info)==0&&
			!strcmp(info.name,route->name);
	}
	return true;
}

bool ipv4_route_add_same(
	const ipv4_route_entry*entry,const ipv4_route_entry*candidate
){
	return entry->dev==candidate->dev&&
		entry->destination==candidate->destination&&
		entry->netmask==candidate->netmask&&
		entry->gateway==candidate->gateway&&
		entry->metric==candidate->metric;
}

bool ipv4_route_delete_matches(
	const ipv4_route_entry*entry,const ipv4_route_info*route
){
	return entry->destination==route->destination&&
		entry->netmask==route->netmask&&entry->gateway==route->gateway&&
		ipv4_route_device_matches(entry,route);
}

ipv4_address_entry*ipv4_address_for_target_locked(
	net_device*dev,uint32_t target
){
	ipv4_address_entry*address,*selected=NULL;
	uint8_t best_prefix=0;
	for(address=ipv4_addresses;address;address=address->next){
		uint8_t prefix;
		uint32_t address_network,target_network;
		if(dev&&address->dev!=dev)continue;
		target_network=ntohl(target)&ntohl(address->netmask);
		address_network=ntohl(address->address)&ntohl(address->netmask);
		if(target_network!=address_network)continue;
		prefix=ipv4_prefix_length(address->netmask);
		if(!selected||prefix>best_prefix){
			selected=address;
			best_prefix=prefix;
		}
	}
	return selected;
}

net_device*ipv4_route_infer_device(uint32_t target,bool reject){
	ipv4_address_entry*address;
	net_device*dev=NULL;
	spinlock_lock(&ipv4_config_lock);
	address=ipv4_address_for_target_locked(NULL,target);
	if(address)dev=netdev_get(address->dev);
	spinlock_unlock(&ipv4_config_lock);
	if(!dev&&reject)dev=netdev_get_loopback();
	return dev;
}

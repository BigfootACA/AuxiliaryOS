/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 addressing, routing, neighbour discovery, packet I/O and ICMPv6.
 */

#define TAG "ipv6"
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
#include<netinet/icmp6.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<linux/ipv6.h>
#include<linux/ipv6_route.h>
#include<kernel/core/atomic.h>
#include<kernel/net/ethernet.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/poll.h>
#include<kernel/net/socket.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/mm/vma.h>
#include "ipv6-private.h"

spinlock ipv6_config_lock=spinlock_initiator;
ipv6_address_entry*ipv6_addresses;
ipv6_route_entry*ipv6_routes;
ipv6_interface_entry*ipv6_interfaces;
ipv6_dns_entry*ipv6_dns_servers;
ipv6_pmtu_entry*ipv6_pmtus;
size_t ipv6_address_count;
size_t ipv6_route_count;
size_t ipv6_interface_count;
size_t ipv6_dns_count;
size_t ipv6_pmtu_count;

spinlock ipv6_neighbor_lock=spinlock_initiator;
ipv6_neighbor_entry*ipv6_neighbors;
ipv6_resolution*ipv6_resolutions;
size_t ipv6_neighbor_count;
size_t ipv6_resolution_count;
size_t ipv6_pending_count;

spinlock ipv6_fragment_lock=spinlock_initiator;
ipv6_fragment_queue*ipv6_fragments;
size_t ipv6_fragment_queue_count;
size_t ipv6_fragment_count;
size_t ipv6_fragment_memory;

uint64_t ipv6_now_ms(void){
	return timer_read_milliseconds();
}

uint64_t ipv6_lifetime_deadline(uint64_t now,uint32_t seconds){
	uint64_t milliseconds;
	if(seconds==IPV6_LIFETIME_FOREVER)return IPV6_INFINITE_DEADLINE;
	milliseconds=(uint64_t)seconds*1000U;
	if(milliseconds>IPV6_INFINITE_DEADLINE-now)
		return IPV6_INFINITE_DEADLINE;
	return now+milliseconds;
}

bool ipv6_deadline_expired(uint64_t deadline,uint64_t now){
	return deadline!=IPV6_INFINITE_DEADLINE&&deadline<=now;
}

uint32_t ipv6_lifetime_remaining(uint64_t deadline,uint64_t now){
	uint64_t remaining;
	if(deadline==IPV6_INFINITE_DEADLINE)return IPV6_LIFETIME_FOREVER;
	if(deadline<=now)return 0;
	remaining=(deadline-now+999U)/1000U;
	return remaining>=IPV6_LIFETIME_FOREVER?
		IPV6_LIFETIME_FOREVER-1U:(uint32_t)remaining;
}

bool ipv6_address_entry_usable(
	const ipv6_address_entry*entry,uint64_t now
){
	return entry&&!ipv6_deadline_expired(entry->valid_until_ms,now)&&
		!(entry->flags&(IPV6_ADDRESS_F_TENTATIVE|IPV6_ADDRESS_F_DADFAILED));
}

bool ipv6_address_equal(
	const struct in6_addr*first,const struct in6_addr*second
){
	return first&&second&&!memcmp(first,second,sizeof(*first));
}

bool ipv6_address_unspecified(const struct in6_addr*address){
	return address&&IN6_IS_ADDR_UNSPECIFIED(address);
}

bool ipv6_address_linklocal(const struct in6_addr*address){
	return address&&IN6_IS_ADDR_LINKLOCAL(address);
}

bool ipv6_address_multicast(const struct in6_addr*address){
	return address&&IN6_IS_ADDR_MULTICAST(address);
}

bool ipv6_address_loopback(const struct in6_addr*address){
	return address&&IN6_IS_ADDR_LOOPBACK(address);
}

uint8_t ipv6_multicast_scope(const struct in6_addr*address){
	return ipv6_address_multicast(address)?address->s6_addr[1]&0x0f:0;
}

bool ipv6_prefix_match(
	const struct in6_addr*address,const struct in6_addr*prefix,
	uint8_t prefix_length
){
	size_t bytes;
	uint8_t bits,mask;
	if(!address||!prefix||prefix_length>128)return false;
	bytes=prefix_length/8;
	bits=prefix_length%8;
	if(bytes&&memcmp(address->s6_addr,prefix->s6_addr,bytes))return false;
	if(!bits)return true;
	mask=(uint8_t)(0xffU<<(8U-bits));
	return (address->s6_addr[bytes]&mask)==(prefix->s6_addr[bytes]&mask);
}

void ipv6_prefix_apply(
	struct in6_addr*out,const struct in6_addr*address,uint8_t prefix_length
){
	size_t bytes=prefix_length/8;
	uint8_t bits=prefix_length%8;
	*out=*address;
	if(bits){
		out->s6_addr[bytes]&=(uint8_t)(0xffU<<(8U-bits));
		bytes++;
	}
	if(bytes<sizeof(out->s6_addr))
		memzero(out->s6_addr+bytes,sizeof(out->s6_addr)-bytes);
}

bool ipv6_prefix_canonical(
	const struct in6_addr*address,uint8_t prefix_length
){
	struct in6_addr canonical;
	if(!address||prefix_length>128)return false;
	ipv6_prefix_apply(&canonical,address,prefix_length);
	return ipv6_address_equal(address,&canonical);
}

bool ipv6_address_all_nodes(const struct in6_addr*address){
	static const uint8_t suffix[14]={0,0,0,0,0,0,0,0,0,0,0,0,0,1};
	return address&&address->s6_addr[0]==0xff&&
		(address->s6_addr[1]==0x01||address->s6_addr[1]==0x02)&&
		!memcmp(address->s6_addr+2,suffix,sizeof(suffix));
}

bool ipv6_address_link_all_nodes(const struct in6_addr*address){
	static const struct in6_addr all_nodes={
		.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0,0,1},
	};
	return ipv6_address_equal(address,&all_nodes);
}

void ipv6_solicited_node(
	struct in6_addr*out,const struct in6_addr*address
){
	*out=(struct in6_addr){
		.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0x01,0xff,0,0,0},
	};
	memcpy(out->s6_addr+13,address->s6_addr+13,3);
}

bool ipv6_solicited_node_for_device(
	net_device*dev,const struct in6_addr*destination
){
	ipv6_address_entry*entry;
	struct in6_addr solicited;
	uint64_t now=ipv6_now_ms();
	bool found=false;
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_addresses;entry;entry=entry->next){
		if(
			entry->dev!=dev||ipv6_deadline_expired(entry->valid_until_ms,now)||
			(entry->flags&IPV6_ADDRESS_F_DADFAILED)
		)continue;
		ipv6_solicited_node(&solicited,&entry->address);
		if(ipv6_address_equal(&solicited,destination)){
			found=true;
			break;
		}
	}
	spinlock_unlock(&ipv6_config_lock);
	return found;
}

ipv6_interface_entry*ipv6_interface_find_locked(net_device*dev){
	ipv6_interface_entry*entry;
	for(entry=ipv6_interfaces;entry;entry=entry->next)
		if(entry->dev==dev)return entry;
	return NULL;
}

int ipv6_interface_ensure(net_device*dev){
	ipv6_interface_entry*entry,*allocated;
	net_device_info info;
	uintn_t dev_flags;
	bool allmulti=false,registered;
	int r;
	if(unlikely(!dev))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(info.type==ARPHRD_ETHER&&!(info.flags&NETDEV_F_MULTICAST))RET(EAFNOSUPPORT);
	spinlock_lock(&ipv6_config_lock);
	entry=ipv6_interface_find_locked(dev);
	spinlock_unlock(&ipv6_config_lock);
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	registered=dev->registered;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	if(!registered)RET(ENODEV);
	if(entry)return 0;
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated))RET(ENOMEM);
	allocated->dev=netdev_get(dev);
	if(unlikely(!allocated->dev)){
		free(allocated);
		RET(ENODEV);
	}
	allocated->hop_limit=64;
	allocated->mtu=info.mtu;
	allocated->next_rs_ms=ipv6_now_ms();
	allocated->accept_ra=true;
	allocated->autoconf=true;
	allocated->accept_ra_default=true;
	if(info.type==ARPHRD_ETHER){
		if((r=netdev_change_rx_mode(dev,NETDEV_F_ALLMULTI,1))!=0){
			netdev_put(allocated->dev);
			free(allocated);
			return r;
		}
		allmulti=true;
	}
	spinlock_lock(&ipv6_config_lock);
	entry=ipv6_interface_find_locked(dev);
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	registered=dev->registered;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	if(registered&&!entry&&ipv6_interface_count<IPV6_INTERFACE_MAX){
		allocated->next=ipv6_interfaces;
		ipv6_interfaces=allocated;
		ipv6_interface_count++;
		allocated=NULL;
	}
	spinlock_unlock(&ipv6_config_lock);
	if(allocated){
		if(allmulti){
			r=netdev_change_rx_mode(dev,NETDEV_F_ALLMULTI,-1);
			if(r&&r!=ENODEV)log_warn("release IPv6 multicast receive mode failed: %s",strerror(r));
		}
		netdev_put(allocated->dev);
		free(allocated);
		if(!registered)RET(ENODEV);
		if(!entry)RET(ENOSPC);
	}
	return 0;
}

int ipv6_interface_policy_set(
	net_device*dev,bool accept_ra,bool autoconf,bool accept_ra_default,
	uint32_t metric,unsigned priority
){
	ipv6_interface_entry*entry;
	ipv6_route_entry*removed=NULL;
	if(unlikely(!dev||metric>32766||priority>32766))RET(EINVAL);
	CHKRET(ipv6_interface_ensure(dev));
	spinlock_lock(&ipv6_config_lock);
	entry=ipv6_interface_find_locked(dev);
	if(entry){
		entry->accept_ra=accept_ra;
		entry->autoconf=autoconf;
		entry->accept_ra_default=accept_ra_default;
		entry->default_metric=metric;
		entry->default_priority=priority;
		entry->default_metric_set=true;
		for(ipv6_route_entry**at=&ipv6_routes;*at;){
			ipv6_route_entry*route=*at;
			if(route->dev==dev&&(route->flags&(RTF_ADDRCONF|RTF_DEFAULT))==
			   (RTF_ADDRCONF|RTF_DEFAULT)){
				if(!accept_ra||!accept_ra_default){
					*at=route->next;
					route->next=removed;
					removed=route;
					ipv6_route_count--;
					continue;
				}
				route->metric=metric;
				route->priority=priority;
			}
			at=&route->next;
		}
	}
	spinlock_unlock(&ipv6_config_lock);
	while(removed){
		ipv6_route_entry*route=removed;
		removed=route->next;
		netdev_put(route->dev);
		free(route);
	}
	return entry?0:ENODEV;
}

void ipv6_address_fill(
	const ipv6_address_entry*entry,ipv6_address_info*info
){
	net_device_info device;
	uint64_t now=ipv6_now_ms();
	memzero(info,sizeof(*info));
	if(netdev_get_info(entry->dev,&device)==0){
		strlcpy(info->name,device.name,sizeof(info->name));
		info->ifindex=device.ifindex;
	}
	info->address=entry->address;
	info->prefix_length=entry->prefix_length;
	info->flags=entry->flags;
	if(ipv6_deadline_expired(entry->preferred_until_ms,now))
		info->flags|=IPV6_ADDRESS_F_DEPRECATED;
	info->valid_lifetime=ipv6_lifetime_remaining(entry->valid_until_ms,now);
	info->preferred_lifetime=ipv6_lifetime_remaining(
		entry->preferred_until_ms,now
	);
}

/* ipv6_config_lock is held by the caller. */
void ipv6_route_clear_source_locked(
	net_device*dev,const struct in6_addr*address
){
	ipv6_route_entry*route;
	for(route=ipv6_routes;route;route=route->next)
		if(route->dev==dev&&ipv6_address_equal(&route->source,address))
			route->source=(struct in6_addr)IN6ADDR_ANY_INIT;
}

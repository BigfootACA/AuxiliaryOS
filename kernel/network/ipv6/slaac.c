/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 stateless address autoconfiguration and address-configuration routes.
 */

#define TAG "ipv6-slaac"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<linux/ipv6_route.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include "ipv6-private.h"

static uint64_t ipv6_slaac_valid_deadline(uint64_t current,uint32_t advertised,uint64_t now){
	uint64_t advertised_deadline=ipv6_lifetime_deadline(now,advertised);
	uint32_t remaining=ipv6_lifetime_remaining(current,now);
	if(advertised==IPV6_LIFETIME_FOREVER||advertised>7200U||advertised>remaining)return advertised_deadline;
	if(remaining<=7200U)return current;
	return ipv6_lifetime_deadline(now,7200U);
}

int ipv6_slaac_address_update(
	net_device*dev,const struct in6_addr*prefix,uint8_t prefix_length,
	bool onlink,uint32_t valid_lifetime,uint32_t preferred_lifetime
){
	ipv6_address_entry*entry,*allocated;
	struct in6_addr address;
	net_device_info info;
	uint64_t now=ipv6_now_ms(),valid_until,preferred_until;
	if(unlikely(!dev||!prefix||prefix_length!=64||preferred_lifetime>valid_lifetime))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN||!ethernet_address_valid(info.dev_addr)))RET(EAFNOSUPPORT);
	address=*prefix;
	address.s6_addr[8]=info.dev_addr[0]^0x02;
	address.s6_addr[9]=info.dev_addr[1];
	address.s6_addr[10]=info.dev_addr[2];
	address.s6_addr[11]=0xff;
	address.s6_addr[12]=0xfe;
	address.s6_addr[13]=info.dev_addr[3];
	address.s6_addr[14]=info.dev_addr[4];
	address.s6_addr[15]=info.dev_addr[5];
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated))RET(ENOMEM);
	allocated->dev=netdev_get(dev);
	if(unlikely(!allocated->dev)){
		free(allocated);
		RET(ENODEV);
	}
	valid_until=ipv6_lifetime_deadline(now,valid_lifetime);
	preferred_until=ipv6_lifetime_deadline(now,preferred_lifetime);
	if(
		valid_until!=IPV6_INFINITE_DEADLINE&&
		(preferred_until==IPV6_INFINITE_DEADLINE||preferred_until>valid_until)
	)preferred_until=valid_until;
	allocated->address=address;
	allocated->prefix_length=prefix_length;
	allocated->flags=IPV6_ADDRESS_F_AUTOCONF;
	allocated->valid_until_ms=valid_until;
	allocated->preferred_until_ms=preferred_until;
	allocated->onlink=onlink;
	if(!(info.flags&NETDEV_F_NOARP)){
		allocated->flags|=IPV6_ADDRESS_F_TENTATIVE;
		allocated->dad_next_ms=now;
	}
	if(preferred_lifetime==0)allocated->flags|=IPV6_ADDRESS_F_DEPRECATED;
	spinlock_lock(&ipv6_config_lock);
	entry=ipv6_address_find_locked(dev,&address);
	if(entry){
		if(entry->flags&IPV6_ADDRESS_F_AUTOCONF){
			entry->valid_until_ms=ipv6_slaac_valid_deadline(entry->valid_until_ms,valid_lifetime,now);
			entry->preferred_until_ms=ipv6_lifetime_deadline(now,preferred_lifetime);
			if(
				entry->valid_until_ms!=IPV6_INFINITE_DEADLINE&&
				(entry->preferred_until_ms==IPV6_INFINITE_DEADLINE||entry->preferred_until_ms>entry->valid_until_ms)
			)entry->preferred_until_ms=entry->valid_until_ms;
			entry->onlink=onlink;
			if(ipv6_deadline_expired(entry->preferred_until_ms,now))entry->flags|=IPV6_ADDRESS_F_DEPRECATED;
			else entry->flags&=~IPV6_ADDRESS_F_DEPRECATED;
			ipv6_maintenance_schedule(MIN(entry->valid_until_ms,entry->preferred_until_ms));
		}
		spinlock_unlock(&ipv6_config_lock);
		netdev_put(allocated->dev);
		free(allocated);
		return 0;
	}
	if(valid_lifetime==0){
		spinlock_unlock(&ipv6_config_lock);
		netdev_put(allocated->dev);
		free(allocated);
		return 0;
	}
	if(ipv6_address_count>=IPV6_ADDRESS_MAX){
		spinlock_unlock(&ipv6_config_lock);
		netdev_put(allocated->dev);
		free(allocated);
		RET(ENOSPC);
	}
	allocated->next=ipv6_addresses;
	ipv6_addresses=allocated;
	ipv6_address_count++;
	ipv6_maintenance_schedule(now);
	spinlock_unlock(&ipv6_config_lock);
	return 0;
}

ipv6_route_entry*ipv6_addrconf_route_find_locked(
	net_device*dev,const struct in6_addr*destination,uint8_t prefix_length,
	const struct in6_addr*gateway,uint32_t required_flags
){
	ipv6_route_entry*entry;
	for(entry=ipv6_routes;entry;entry=entry->next)
		if(
			entry->dev==dev&&entry->prefix_length==prefix_length&&
			(entry->flags&required_flags)==required_flags&&
			ipv6_address_equal(&entry->destination,destination)&&ipv6_address_equal(&entry->gateway,gateway)
		)return entry;
	return NULL;
}

int ipv6_prefix_route_update(
	net_device*dev,const struct in6_addr*prefix,uint8_t prefix_length,
	bool onlink,uint32_t valid_lifetime,uint32_t mtu
){
	static const struct in6_addr unspecified=IN6ADDR_ANY_INIT;
	ipv6_route_entry*entry,*allocated=NULL,*removed=NULL;
	ipv6_interface_entry*interface;
	struct in6_addr destination;
	uint64_t now=ipv6_now_ms();
	if(unlikely(!dev||!prefix||prefix_length>128))RET(EINVAL);
	ipv6_prefix_apply(&destination,prefix,prefix_length);
	if(onlink&&valid_lifetime){
		allocated=zalloc(sizeof(*allocated));
		if(unlikely(!allocated))RET(ENOMEM);
		allocated->dev=netdev_get(dev);
		if(unlikely(!allocated->dev)){
			free(allocated);
			RET(ENODEV);
		}
		allocated->destination=destination;
		allocated->prefix_length=prefix_length;
		allocated->metric=IP6_RT_PRIO_ADDRCONF;
		spinlock_lock(&ipv6_config_lock);
		interface=ipv6_interface_find_locked(dev);
		if(interface&&interface->default_metric)
			allocated->metric=interface->default_metric;
		spinlock_unlock(&ipv6_config_lock);
		allocated->mtu=mtu;
		allocated->flags=RTF_UP|RTF_ADDRCONF|RTF_PREFIX_RT;
		allocated->expires_at_ms=ipv6_lifetime_deadline(now,valid_lifetime);
		if(allocated->expires_at_ms!=IPV6_INFINITE_DEADLINE)allocated->flags|=RTF_EXPIRES;
	}
	spinlock_lock(&ipv6_config_lock);
	entry=ipv6_addrconf_route_find_locked(dev,&destination,prefix_length,&unspecified,RTF_ADDRCONF|RTF_PREFIX_RT);
	if(!onlink||!valid_lifetime){
		if(entry){
			for(ipv6_route_entry**at=&ipv6_routes;*at;at=&(*at)->next)if(*at==entry){
				*at=entry->next;
				break;
			}
			ipv6_route_count--;
			removed=entry;
		}
	}else if(entry){
		entry->expires_at_ms=allocated->expires_at_ms;
		ipv6_maintenance_schedule(entry->expires_at_ms);
		entry->mtu=mtu;
		entry->flags=allocated->flags;
	}else if(ipv6_route_count<IPV6_ROUTE_MAX){
		allocated->next=ipv6_routes;
		ipv6_routes=allocated;
		ipv6_route_count++;
		ipv6_maintenance_schedule(allocated->expires_at_ms);
		allocated=NULL;
	}else{
		spinlock_unlock(&ipv6_config_lock);
		if(allocated){
			netdev_put(allocated->dev);
			free(allocated);
		}
		RET(ENOSPC);
	}
	spinlock_unlock(&ipv6_config_lock);
	if(allocated){
		netdev_put(allocated->dev);
		free(allocated);
	}
	if(removed){
		netdev_put(removed->dev);
		free(removed);
	}
	return 0;
}

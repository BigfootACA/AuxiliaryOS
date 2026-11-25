/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 route lookup, PMTU, neighbour cache, and packet construction.
 */

#define TAG "ipv6-route-neighbor"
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
#include<linux/if_ether.h>
#include<linux/ipv6.h>
#include<linux/ipv6_route.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include "ipv6-private.h"

void ipv6_pmtu_expire(uint64_t now){
	ipv6_pmtu_entry*expired=NULL,*entry;
	spinlock_lock(&ipv6_config_lock);
	for(ipv6_pmtu_entry**at=&ipv6_pmtus;*at;){
		entry=*at;
		if(entry->expires_at_ms>now){
			at=&entry->next;
			continue;
		}
		*at=entry->next;
		entry->next=expired;
		expired=entry;
		ipv6_pmtu_count--;
	}
	spinlock_unlock(&ipv6_config_lock);
	ipv6_pmtu_entries_free(expired);
}

static int ipv6_route_lookup_info(
	const struct in6_addr*destination,uint32_t bound_ifindex,bool dont_route,
	ipv6_route_result*result,ipv6_route_info*info
){
	ipv6_address_entry*address,*selected_address=NULL,*source;
	ipv6_route_entry*route,*selected_route=NULL;
	uint8_t best_prefix=0;
	uint32_t best_metric=UINT32_MAX;
	uint64_t now=ipv6_now_ms();
	net_device*bound=NULL,*loopback=NULL;
	if(unlikely(!destination||!result||ipv6_address_unspecified(destination)))
		RET(EDESTADDRREQ);
	memzero(result,sizeof(*result));
	if((ipv6_address_linklocal(destination)||
		(ipv6_address_multicast(destination)&&ipv6_multicast_scope(destination)<=2))&&
		!bound_ifindex)RET(EINVAL);
	if(bound_ifindex){
		if(!(bound=netdev_get_by_index(bound_ifindex)))return errno?:ENODEV;
		(void)ipv6_link_local_ensure(bound);
		netdev_put(bound);
		bound=NULL;
	}
	spinlock_lock(&ipv6_config_lock);
	for(address=ipv6_addresses;address;address=address->next){
		uint8_t prefix;
		bool matches;
		if(!ipv6_address_entry_usable(address,now))continue;
		if(ipv6_address_equal(&address->address,destination)){
			bool match=!bound_ifindex||bound_ifindex==address->dev->ifindex;
			if(!match&&!loopback)loopback=netdev_get_loopback();
			if(match||(loopback&&bound_ifindex==loopback->ifindex)){
				selected_address=address;
				selected_route=NULL;
				best_prefix=128;
				best_metric=0;
				break;
			}
		}
		if(bound_ifindex&&address->dev->ifindex!=bound_ifindex)continue;
		if(ipv6_address_multicast(destination)){
			if(ipv6_multicast_scope(destination)<=2&&!ipv6_address_linklocal(&address->address))continue;
			prefix=0;
		}else{
			matches=address->onlink&&ipv6_prefix_match(
				destination,&address->address,address->prefix_length
			);
			if(!matches)continue;
			prefix=address->prefix_length;
		}
		if(!selected_address||prefix>best_prefix){
			selected_address=address;
			selected_route=NULL;
			best_prefix=prefix;
			best_metric=0;
		}
	}
	for(route=ipv6_routes;route;route=route->next){
		bool better,matches;
		if(!(route->flags&RTF_UP)||ipv6_deadline_expired(route->expires_at_ms,now))continue;
		if(dont_route&&(route->flags&RTF_GATEWAY))continue;
		if(bound_ifindex&&route->dev->ifindex!=bound_ifindex)continue;
		matches=ipv6_prefix_match(
			destination,&route->destination,route->prefix_length
		);
		if(!matches)continue;
		better=route->metric<best_metric;
		if(!route->prefix_length&&selected_route&&
		   !((route->flags|selected_route->flags)&RTF_REJECT)){
			better=netdev_default_route_better(route->metric,route->priority,
				route->dev->ifindex,best_metric,selected_route->priority,
				selected_route->dev->ifindex);
			if((route->flags&selected_route->flags&RTF_ADDRCONF)&&
			   route->dev==selected_route->dev&&route->metric==best_metric&&
			   route->priority==selected_route->priority)
				better=route->router_preference>selected_route->router_preference;
		}
		if((selected_address||selected_route)&&(route->prefix_length<best_prefix||
		   (route->prefix_length==best_prefix&&!better)))continue;
		if(!route->prefix_length&&!(route->flags&RTF_REJECT)){
			if(!netdev_default_route_up(route->dev))continue;
			source=ipv6_address_find_locked(route->dev,&route->source);
			if(!ipv6_address_entry_usable(source,now)&&
			   !ipv6_source_for_target_locked(route->dev,destination))
				continue;
		}
		selected_route=route;
		selected_address=NULL;
		best_prefix=route->prefix_length;
		best_metric=route->metric;
	}
	if(selected_address&&ipv6_address_equal(&selected_address->address,destination)&&!loopback)
		loopback=netdev_get_loopback();
	if(
		selected_address&&ipv6_address_equal(&selected_address->address,destination)&&
		loopback&&(!bound_ifindex||bound_ifindex==loopback->ifindex||
		bound_ifindex==selected_address->dev->ifindex)
	){
		result->device=loopback;
		loopback=NULL;
		result->source=*destination;
		result->next_hop=*destination;
		result->flags=RTF_UP;
	}else if(selected_address){
		result->device=netdev_get(selected_address->dev);
		result->source=selected_address->address;
		result->next_hop=*destination;
		result->flags=RTF_UP;
	}else if(selected_route){
		if(selected_route->flags&RTF_REJECT){
			spinlock_unlock(&ipv6_config_lock);
			if(loopback)netdev_put(loopback);
			RET(EHOSTUNREACH);
		}
		result->device=netdev_get(selected_route->dev);
		result->next_hop=(selected_route->flags&RTF_GATEWAY)?
			selected_route->gateway:*destination;
		result->source=selected_route->source;
		result->mtu=selected_route->mtu;
		result->flags=selected_route->flags;
		if(!ipv6_address_unspecified(&result->source)){
			source=ipv6_address_find_locked(
				selected_route->dev,&result->source
			);
			if(!source||!ipv6_address_entry_usable(source,now))
				result->source=(struct in6_addr)IN6ADDR_ANY_INIT;
		}
		if(ipv6_address_unspecified(&result->source)){
			source=ipv6_source_for_target_locked(
				selected_route->dev,destination
			);
			if(source)result->source=source->address;
		}
	}
	if(result->device){
		ipv6_pmtu_entry*pmtu=ipv6_pmtu_find_locked(
			result->device,destination,now
		);
		if(pmtu&&(!result->mtu||pmtu->mtu<result->mtu))
			result->mtu=pmtu->mtu;
		if(info){
			memzero(info,sizeof(*info));
			info->ifindex=result->device->ifindex;
			info->source=result->source;
			info->mtu=result->mtu;
			info->flags=result->flags;
			if(selected_route){
				info->destination=selected_route->destination;
				info->gateway=selected_route->gateway;
				info->prefix_length=selected_route->prefix_length;
				info->metric=selected_route->metric;
				info->priority=selected_route->priority;
			}else{
				info->prefix_length=ipv6_address_equal(&selected_address->address,
					destination)?128:selected_address->prefix_length;
				ipv6_prefix_apply(&info->destination,destination,info->prefix_length);
			}
		}
	}
	spinlock_unlock(&ipv6_config_lock);
	if(loopback)netdev_put(loopback);
	if(!result->device)RET(ENETUNREACH);
	if(ipv6_address_unspecified(&result->source)){
		netdev_put(result->device);
		result->device=NULL;
		RET(EADDRNOTAVAIL);
	}
	return 0;
}

int ipv6_route_lookup(const struct in6_addr*destination,uint32_t bound_ifindex,
	bool dont_route,ipv6_route_result*result){
	return ipv6_route_lookup_info(destination,bound_ifindex,dont_route,result,NULL);
}

int ipv6_route_query(const struct in6_addr*destination,uint32_t bound_ifindex,
	ipv6_route_info*info){
	ipv6_route_result result;
	CHKRET(ipv6_route_lookup_info(destination,bound_ifindex,false,&result,info));
	netdev_put(result.device);
	return 0;
}

bool ipv6_source_on_device(net_device*dev,const struct in6_addr*source){
	net_device_info info;
	if(ipv6_address_on_device(dev,source))return true;
	return dev&&netdev_get_info(dev,&info)==0&&info.type==ARPHRD_LOOPBACK&&
		ipv6_address_is_local(source);
}

int ipv6_route_resolve(
	const struct in6_addr*destination,uint32_t bound_ifindex,
	net_device**device,struct in6_addr*source,struct in6_addr*next_hop
){
	ipv6_route_result result;
	if(unlikely(!device||!source||!next_hop))RET(EINVAL);
	CHKRET(ipv6_route_lookup(destination,bound_ifindex,false,&result));
	*device=result.device;
	*source=result.source;
	*next_hop=result.next_hop;
	return 0;
}

int ipv6_pmtu_update_lifetime(
	const struct in6_addr*source,const struct in6_addr*destination,
	uint32_t advertised,uint64_t lifetime,uint32_t*effective,uint32_t*ifindex
){
	ipv6_address_entry*address;
	ipv6_pmtu_entry*entry,*allocated=NULL;
	ipv6_route_result route;
	net_device_info device;
	uint64_t now=ipv6_now_ms();
	uint32_t bound_ifindex=0,current,mtu;
	int r;
	if(effective)*effective=0;
	if(ifindex)*ifindex=0;
	if(
		unlikely(
			!source||!destination||!effective||!ifindex||
			ipv6_address_unspecified(source)||ipv6_address_unspecified(destination)||
			ipv6_address_multicast(source)
		)
	)RET(EINVAL);
	ipv6_pmtu_expire(now);
	spinlock_lock(&ipv6_config_lock);
	for(address=ipv6_addresses;address;address=address->next)
		if(ipv6_address_entry_usable(address,now)&&ipv6_address_equal(&address->address,source)){
			bound_ifindex=address->dev->ifindex;
			break;
		}
	spinlock_unlock(&ipv6_config_lock);
	if(!bound_ifindex)RET(EADDRNOTAVAIL);
	CHKRET(ipv6_route_lookup(destination,bound_ifindex,false,&route));
	if((r=netdev_get_info(route.device,&device))!=0)goto done;
	current=route.mtu?MIN(route.mtu,device.mtu):device.mtu;
	mtu=MAX(advertised,(uint32_t)IPV6_MIN_MTU);
	if(mtu>=current)goto done;
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated)){
		r=errno?:ENOMEM;
		goto done;
	}
	allocated->dev=netdev_get(route.device);
	if(unlikely(!allocated->dev)){
		free(allocated);
		r=errno?:ENOMEM;
		goto done;
	}
	allocated->destination=*destination;
	allocated->mtu=mtu;
	allocated->expires_at_ms=now+lifetime;
	spinlock_lock(&ipv6_config_lock);
	entry=ipv6_pmtu_find_locked(route.device,destination,now);
	if(entry){
		if(mtu<entry->mtu){
			entry->mtu=mtu;
			entry->expires_at_ms=allocated->expires_at_ms;
			ipv6_maintenance_schedule(entry->expires_at_ms);
			*effective=mtu;
		}
	}else if(ipv6_pmtu_count<IPV6_PMTU_MAX){
		allocated->next=ipv6_pmtus;
		ipv6_pmtus=allocated;
		ipv6_pmtu_count++;
		ipv6_maintenance_schedule(allocated->expires_at_ms);
		*effective=mtu;
		allocated=NULL;
	}else r=ENOSPC;
	spinlock_unlock(&ipv6_config_lock);
	if(*effective)*ifindex=route.device->ifindex;
	if(allocated){
		netdev_put(allocated->dev);
		free(allocated);
	}
	done:
	netdev_put(route.device);
	if(r)return SETERR(r);
	return 0;
}

int ipv6_pmtu_update(
	const struct in6_addr*source,const struct in6_addr*destination,
	uint32_t advertised,uint32_t*effective,uint32_t*ifindex
){
	return ipv6_pmtu_update_lifetime(source,destination,advertised,
		IPV6_PMTU_LIFETIME_MS,effective,ifindex);
}

ipv6_neighbor_entry*ipv6_neighbor_find_locked(
	net_device*dev,const struct in6_addr*address
){
	ipv6_neighbor_entry*entry;
	for(entry=ipv6_neighbors;entry;entry=entry->next)
		if(entry->dev==dev&&ipv6_address_equal(&entry->address,address))
			return entry;
	return NULL;
}

int ipv6_neighbor_lookup_internal(
	net_device*dev,const struct in6_addr*address,
	uint8_t hardware[ETH_ALEN],uint16_t*flags
){
	ipv6_neighbor_entry*entry;
	if(!dev||!address||!hardware)return EINVAL;
	spinlock_lock(&ipv6_neighbor_lock);
	entry=ipv6_neighbor_find_locked(dev,address);
	if(!entry||!(entry->flags&IPV6_NEIGHBOR_F_COMPLETE)){
		spinlock_unlock(&ipv6_neighbor_lock);
		return ENOENT;
	}
	memcpy(hardware,entry->hardware,ETH_ALEN);
	if(flags)*flags=entry->flags;
	spinlock_unlock(&ipv6_neighbor_lock);
	return 0;
}

void ipv6_neighbor_entry_free(ipv6_neighbor_entry*entry){
	if(!entry)return;
	netdev_put(entry->dev);
	free(entry);
}

bool ipv6_neighbor_learn(
	net_device*dev,const struct in6_addr*address,
	const uint8_t hardware[ETH_ALEN]
){
	ipv6_neighbor_entry*entry,*allocated=NULL,*evicted=NULL;
	bool installed=false;
	if(!dev||!address||ipv6_address_unspecified(address)||ipv6_address_multicast(address)||!ethernet_address_valid(hardware))
		return false;
	spinlock_lock(&ipv6_neighbor_lock);
	entry=ipv6_neighbor_find_locked(dev,address);
	if(entry){
		if(!(entry->flags&IPV6_NEIGHBOR_F_PERMANENT)){
			memcpy(entry->hardware,hardware,ETH_ALEN);
			entry->flags|=IPV6_NEIGHBOR_F_COMPLETE;
		}
		installed=(entry->flags&IPV6_NEIGHBOR_F_COMPLETE)!=0;
		spinlock_unlock(&ipv6_neighbor_lock);
		return installed;
	}
	spinlock_unlock(&ipv6_neighbor_lock);
	allocated=zalloc(sizeof(*allocated));
	if(!allocated)return false;
	allocated->dev=netdev_get(dev);
	if(!allocated->dev){
		free(allocated);
		return false;
	}
	allocated->address=*address;
	memcpy(allocated->hardware,hardware,ETH_ALEN);
	allocated->flags=IPV6_NEIGHBOR_F_COMPLETE;
	spinlock_lock(&ipv6_neighbor_lock);
	entry=ipv6_neighbor_find_locked(dev,address);
	if(entry){
		if(!(entry->flags&IPV6_NEIGHBOR_F_PERMANENT)){
			memcpy(entry->hardware,hardware,ETH_ALEN);
			entry->flags|=IPV6_NEIGHBOR_F_COMPLETE;
		}
		installed=(entry->flags&IPV6_NEIGHBOR_F_COMPLETE)!=0;
		spinlock_unlock(&ipv6_neighbor_lock);
		ipv6_neighbor_entry_free(allocated);
		return installed;
	}
	if(ipv6_neighbor_count>=IPV6_NEIGHBOR_MAX){
		ipv6_neighbor_entry**at;
		for(at=&ipv6_neighbors;*at;at=&(*at)->next)
			if(!((*at)->flags&IPV6_NEIGHBOR_F_PERMANENT))break;
		if(*at){
			evicted=*at;
			*at=evicted->next;
			ipv6_neighbor_count--;
		}
	}
	if(ipv6_neighbor_count<IPV6_NEIGHBOR_MAX){
		allocated->next=ipv6_neighbors;
		ipv6_neighbors=allocated;
		ipv6_neighbor_count++;
		installed=true;
		allocated=NULL;
	}
	spinlock_unlock(&ipv6_neighbor_lock);
	ipv6_neighbor_entry_free(evicted);
	ipv6_neighbor_entry_free(allocated);
	return installed;
}

static void ipv6_neighbor_fill(
	const ipv6_neighbor_entry*entry,ipv6_neighbor_info*info
){
	net_device_info device;
	memzero(info,sizeof(*info));
	if(netdev_get_info(entry->dev,&device)==0){
		strlcpy(info->name,device.name,sizeof(info->name));
		info->ifindex=device.ifindex;
	}
	info->address=entry->address;
	memcpy(info->hardware,entry->hardware,ETH_ALEN);
	info->flags=entry->flags;
}

int ipv6_neighbor_set(
	net_device*dev,const struct in6_addr*address,
	const uint8_t hardware[ETH_ALEN],uint16_t flags
){
	ipv6_neighbor_entry*entry,*allocated;
	net_device_info info;
	if(unlikely(!dev||!address||ipv6_address_unspecified(address)||ipv6_address_multicast(address)||!ethernet_address_valid(hardware)))
		RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))
		RET(EAFNOSUPPORT);
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated))RET(ENOMEM);
	allocated->dev=netdev_get(dev);
	if(unlikely(!allocated->dev)){
		free(allocated);
		RET(ENODEV);
	}
	allocated->address=*address;
	memcpy(allocated->hardware,hardware,ETH_ALEN);
	allocated->flags=flags|IPV6_NEIGHBOR_F_COMPLETE;
	spinlock_lock(&ipv6_neighbor_lock);
	entry=ipv6_neighbor_find_locked(dev,address);
	if(entry){
		memcpy(entry->hardware,hardware,ETH_ALEN);
		entry->flags=allocated->flags;
		spinlock_unlock(&ipv6_neighbor_lock);
		ipv6_neighbor_entry_free(allocated);
		ipv6_pending_flush(dev,address);
		return 0;
	}
	if(ipv6_neighbor_count>=IPV6_NEIGHBOR_MAX){
		spinlock_unlock(&ipv6_neighbor_lock);
		ipv6_neighbor_entry_free(allocated);
		RET(ENOSPC);
	}
	allocated->next=ipv6_neighbors;
	ipv6_neighbors=allocated;
	ipv6_neighbor_count++;
	spinlock_unlock(&ipv6_neighbor_lock);
	ipv6_pending_flush(dev,address);
	return 0;
}

int ipv6_neighbor_delete(
	net_device*dev,const struct in6_addr*address
){
	ipv6_neighbor_entry**at,*entry;
	if(unlikely(!dev||!address))RET(EINVAL);
	spinlock_lock(&ipv6_neighbor_lock);
	for(at=&ipv6_neighbors;*at;at=&(*at)->next)
		if((*at)->dev==dev&&ipv6_address_equal(&(*at)->address,address))break;
	if(!*at){
		spinlock_unlock(&ipv6_neighbor_lock);
		RET(ENXIO);
	}
	entry=*at;
	*at=entry->next;
	ipv6_neighbor_count--;
	spinlock_unlock(&ipv6_neighbor_lock);
	ipv6_neighbor_entry_free(entry);
	return 0;
}

int ipv6_neighbor_lookup(
	net_device*dev,const struct in6_addr*address,
	uint8_t hardware[ETH_ALEN],uint16_t*flags
){
	if(unlikely(!dev||!address||!hardware))RET(EINVAL);
	if(ipv6_neighbor_lookup_internal(dev,address,hardware,flags)!=0)RET(ENXIO);
	return 0;
}

int ipv6_neighbor_snapshot(
	ipv6_neighbor_info*out,size_t capacity,size_t*written,size_t*total
){
	ipv6_neighbor_entry*entry;
	size_t used=0,count=0;
	if(unlikely(capacity&&!out))RET(EINVAL);
	spinlock_lock(&ipv6_neighbor_lock);
	for(entry=ipv6_neighbors;entry;entry=entry->next){
		if(used<capacity)ipv6_neighbor_fill(entry,&out[used++]);
		count++;
	}
	spinlock_unlock(&ipv6_neighbor_lock);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

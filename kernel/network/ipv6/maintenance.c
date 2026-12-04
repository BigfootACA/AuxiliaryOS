/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 address, route, DNS, PMTU, fragment, DAD, and router maintenance.
 */

#define TAG "ipv6-maintenance"
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<net/route.h>
#include<netinet/in.h>
#include<linux/ipv6_route.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include "ipv6-private.h"

typedef struct ipv6_maintenance_action{
	net_device*dev;
	struct in6_addr source;
	struct in6_addr target;
	bool router_solicitation;
}ipv6_maintenance_action;

static const struct in6_addr all_routers={
	.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0,0,2},
};

static bool ipv6_device_up(const net_device*dev){
	return __atomic_load_n(&dev->flags,__ATOMIC_ACQUIRE)&NETDEV_F_UP;
}

static bool ipv6_dad_pending(const ipv6_address_entry*address){
	return (address->flags&(IPV6_ADDRESS_F_TENTATIVE|IPV6_ADDRESS_F_DADFAILED))==
		IPV6_ADDRESS_F_TENTATIVE&&ipv6_device_up(address->dev);
}

static bool ipv6_rs_pending(const ipv6_interface_entry*interface){
	return !interface->ra_received&&interface->rs_probes<IPV6_RS_TRANSMITS&&
		ipv6_device_up(interface->dev);
}

uint64_t ipv6_config_next_deadline(void){
	uint64_t next=IPV6_INFINITE_DEADLINE;
	spinlock_lock(&ipv6_config_lock);
	for(ipv6_address_entry*a=ipv6_addresses;a;a=a->next){
		next=MIN(next,a->valid_until_ms);
		if(!(a->flags&IPV6_ADDRESS_F_DEPRECATED))next=MIN(next,a->preferred_until_ms);
		if(ipv6_dad_pending(a))next=MIN(next,a->dad_next_ms);
	}
	for(ipv6_route_entry*r=ipv6_routes;r;r=r->next)
		if(r->flags&RTF_EXPIRES)next=MIN(next,r->expires_at_ms);
	for(ipv6_dns_entry*d=ipv6_dns_servers;d;d=d->next)next=MIN(next,d->expires_at_ms);
	for(ipv6_pmtu_entry*p=ipv6_pmtus;p;p=p->next)next=MIN(next,p->expires_at_ms);
	for(ipv6_interface_entry*i=ipv6_interfaces;i;i=i->next)
		if(ipv6_rs_pending(i)&&ipv6_source_for_target_locked(i->dev,&all_routers))
			next=MIN(next,i->next_rs_ms);
	spinlock_unlock(&ipv6_config_lock);
	return next;
}

void ipv6_config_maintenance(void){
	ipv6_maintenance_action actions[IPV6_MAINTENANCE_ACTION_MAX];
	ipv6_address_entry*addresses=NULL,*address;
	ipv6_route_entry*routes=NULL,*route;
	ipv6_dns_entry*dns_servers=NULL,*dns;
	uint64_t now=ipv6_now_ms();
	size_t action_count=0;
	ipv6_pmtu_expire(now);
	spinlock_lock(&ipv6_config_lock);
	for(ipv6_address_entry**at=&ipv6_addresses;*at;){
		net_device*dev;
		address=*at;
		if(ipv6_deadline_expired(address->valid_until_ms,now)){
			*at=address->next;
			address->next=addresses;
			addresses=address;
			ipv6_address_count--;
			ipv6_route_clear_source_locked(address->dev,&address->address);
			continue;
		}
		if(ipv6_deadline_expired(address->preferred_until_ms,now))
			address->flags|=IPV6_ADDRESS_F_DEPRECATED;
		if(ipv6_dad_pending(address)&&address->dad_next_ms<=now){
			if(address->dad_probes>=IPV6_DAD_TRANSMITS)
				address->flags&=~IPV6_ADDRESS_F_TENTATIVE;
			else if(action_count<ARRAY_SIZE(actions)&&(dev=netdev_get(address->dev))){
				actions[action_count]=(ipv6_maintenance_action){
					.dev=dev,
					.target=address->address,
				};
				action_count++;
			}
		}
		at=&address->next;
	}
	for(ipv6_route_entry**at=&ipv6_routes;*at;){
		route=*at;
		if((route->flags&RTF_EXPIRES)&&ipv6_deadline_expired(route->expires_at_ms,now)){
			*at=route->next;
			route->next=routes;
			routes=route;
			ipv6_route_count--;
			continue;
		}
		at=&route->next;
	}
	for(ipv6_dns_entry**at=&ipv6_dns_servers;*at;){
		dns=*at;
		if(ipv6_deadline_expired(dns->expires_at_ms,now)){
			*at=dns->next;
			dns->next=dns_servers;
			dns_servers=dns;
			ipv6_dns_count--;
			continue;
		}
		at=&dns->next;
	}
	for(ipv6_interface_entry*interface=ipv6_interfaces;interface;interface=interface->next){
		ipv6_address_entry*source;
		net_device*dev;
		if(!ipv6_rs_pending(interface)||interface->next_rs_ms>now)continue;
		source=ipv6_source_for_target_locked(interface->dev,&all_routers);
		if(!source)continue;
		if(action_count<ARRAY_SIZE(actions)&&(dev=netdev_get(interface->dev))){
			actions[action_count]=(ipv6_maintenance_action){
				.dev=dev,
				.source=source->address,
				.router_solicitation=true,
			};
			action_count++;
		}
	}
	spinlock_unlock(&ipv6_config_lock);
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
	while(dns_servers){
		dns=dns_servers;
		dns_servers=dns->next;
		netdev_put(dns->dev);
		free(dns);
	}
	for(size_t i=0;i<action_count;i++){
		int r;
		uint64_t completed_at=ipv6_now_ms();
		if(actions[i].router_solicitation){
			r=ipv6_ndp_send_router_solicitation(actions[i].dev,&actions[i].source);
			spinlock_lock(&ipv6_config_lock);
			ipv6_interface_entry*interface=ipv6_interface_find_locked(actions[i].dev);
			if(interface){
				if(!r)interface->rs_probes++;
				interface->next_rs_ms=completed_at+(r?IPV6_DAD_RETRANS_MS:IPV6_RS_INTERVAL_MS);
			}
			spinlock_unlock(&ipv6_config_lock);
		}else{
			static const struct in6_addr unspecified=IN6ADDR_ANY_INIT;
			r=ipv6_ndp_send_request(actions[i].dev,&unspecified,&actions[i].target);
			spinlock_lock(&ipv6_config_lock);
			address=ipv6_address_find_locked(actions[i].dev,&actions[i].target);
			if(address&&(address->flags&IPV6_ADDRESS_F_TENTATIVE)&&!(address->flags&IPV6_ADDRESS_F_DADFAILED)){
				if(!r)address->dad_probes++;
				address->dad_next_ms=completed_at+IPV6_DAD_RETRANS_MS;
			}
			spinlock_unlock(&ipv6_config_lock);
		}
		netdev_put(actions[i].dev);
	}
}

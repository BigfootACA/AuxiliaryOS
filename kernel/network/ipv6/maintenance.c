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

void ipv6_config_maintenance(void){
	static const struct in6_addr all_routers={
		.s6_addr={0xff,0x02,0,0,0,0,0,0,0,0,0,0,0,0,0,2},
	};
	ipv6_maintenance_action actions[IPV6_MAINTENANCE_ACTION_MAX];
	ipv6_address_entry*addresses=NULL,*address;
	ipv6_route_entry*routes=NULL,*route;
	ipv6_dns_entry*dns_servers=NULL,*dns;
	uint64_t now=ipv6_now_ms();
	size_t action_count=0;
	if(now-ipv6_last_device_scan_ms>=IPV6_CONFIG_SCAN_MS){
		ipv6_last_device_scan_ms=now;
		(void)ipv6_autoconfigure_snapshot_devices();
	}
	ipv6_pmtu_expire(now);
	ipv6_fragment_expire(now);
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
		if(
			(address->flags&IPV6_ADDRESS_F_TENTATIVE)&&
			!(address->flags&IPV6_ADDRESS_F_DADFAILED)&&
			address->dad_next_ms<=now
		){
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
		if(
			interface->ra_received||interface->rs_probes>=IPV6_RS_TRANSMITS||
			interface->next_rs_ms>now||
			!(__atomic_load_n(&interface->dev->flags,__ATOMIC_ACQUIRE)&NETDEV_F_UP)
		)continue;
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

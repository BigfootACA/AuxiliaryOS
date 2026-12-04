/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 subsystem initialization and per-device cleanup.
 */

#define TAG "ipv6-lifecycle"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/net/event.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include "ipv6-private.h"

void ipv6_device_cleanup(net_device*dev){
	ipv6_address_entry**address_at,*address,*addresses=NULL;
	ipv6_route_entry**route_at,*route,*routes=NULL;
	ipv6_interface_entry**interface_at,*interface,*interfaces=NULL;
	ipv6_dns_entry**dns_at,*dns,*dns_servers=NULL;
	ipv6_pmtu_entry**pmtu_at,*pmtu,*pmtus=NULL;
	ipv6_neighbor_entry**neighbor_at,*neighbor,*neighbors=NULL;
	ipv6_fragment_queue*fragments=NULL,*fragment;
	if(!dev)return;
	spinlock_lock(&ipv6_config_lock);
	for(address_at=&ipv6_addresses;*address_at;){
		if((*address_at)->dev!=dev){
			address_at=&(*address_at)->next;
			continue;
		}
		address=*address_at;
		*address_at=address->next;
		address->next=addresses;
		addresses=address;
		ipv6_address_count--;
	}
	for(route_at=&ipv6_routes;*route_at;){
		if((*route_at)->dev!=dev){
			route_at=&(*route_at)->next;
			continue;
		}
		route=*route_at;
		*route_at=route->next;
		route->next=routes;
		routes=route;
		ipv6_route_count--;
	}
	for(interface_at=&ipv6_interfaces;*interface_at;){
		if((*interface_at)->dev!=dev){
			interface_at=&(*interface_at)->next;
			continue;
		}
		interface=*interface_at;
		*interface_at=interface->next;
		interface->next=interfaces;
		interfaces=interface;
		ipv6_interface_count--;
	}
	for(dns_at=&ipv6_dns_servers;*dns_at;){
		if((*dns_at)->dev!=dev){
			dns_at=&(*dns_at)->next;
			continue;
		}
		dns=*dns_at;
		*dns_at=dns->next;
		dns->next=dns_servers;
		dns_servers=dns;
		ipv6_dns_count--;
	}
	for(pmtu_at=&ipv6_pmtus;*pmtu_at;){
		if((*pmtu_at)->dev!=dev){
			pmtu_at=&(*pmtu_at)->next;
			continue;
		}
		pmtu=*pmtu_at;
		*pmtu_at=pmtu->next;
		pmtu->next=pmtus;
		pmtus=pmtu;
		ipv6_pmtu_count--;
	}
	spinlock_unlock(&ipv6_config_lock);
	spinlock_lock(&ipv6_neighbor_lock);
	for(neighbor_at=&ipv6_neighbors;*neighbor_at;){
		if((*neighbor_at)->dev!=dev){
			neighbor_at=&(*neighbor_at)->next;
			continue;
		}
		neighbor=*neighbor_at;
		*neighbor_at=neighbor->next;
		neighbor->next=neighbors;
		neighbors=neighbor;
		ipv6_neighbor_count--;
	}
	spinlock_unlock(&ipv6_neighbor_lock);
	ipv6_pending_discard_device(dev);
	spinlock_lock(&ipv6_fragment_lock);
	for(ipv6_fragment_queue**at=&ipv6_fragments;*at;){
		if((*at)->dev!=dev){
			at=&(*at)->next;
			continue;
		}
		fragment=*at;
		*at=fragment->next;
		fragment->next=fragments;
		fragments=fragment;
	}
	spinlock_unlock(&ipv6_fragment_lock);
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
	while(interfaces){
		interface=interfaces;
		interfaces=interface->next;
		netdev_put(interface->dev);
		free(interface);
	}
	while(dns_servers){
		dns=dns_servers;
		dns_servers=dns->next;
		netdev_put(dns->dev);
		free(dns);
	}
	ipv6_pmtu_entries_free(pmtus);
	while(neighbors){
		neighbor=neighbors;
		neighbors=neighbor->next;
		ipv6_neighbor_entry_free(neighbor);
	}
	while(fragments){
		fragment=fragments;
		fragments=fragment->next;
		fragment->next=NULL;
		ipv6_fragment_queue_destroy(fragment);
	}
}

static void ipv6_loopback_add(net_device*dev){
	static const struct in6_addr loopback=IN6ADDR_LOOPBACK_INIT;
	int r;
	if(!dev)return;
	r=ipv6_address_add(dev,&loopback,128,
		IPV6_ADDRESS_F_PERMANENT|IPV6_ADDRESS_F_AUTOCONF);
	if(r&&r!=EEXIST)log_warn("configure IPv6 loopback failed: %s",strerror(r));
}

static void ipv6_device_event(const netdev_event*event){
	net_device_info info;
	net_device*dev=event->dev;
	if(!dev)return;
	switch(event->type){
		case NETDEV_EVENT_REMOVE:
			ipv6_device_cleanup(dev);
			return;
		case NETDEV_EVENT_ADD:
		case NETDEV_EVENT_ADMIN:
		case NETDEV_EVENT_MAC:
		case NETDEV_EVENT_CHANGE:
			break;
		default:
			return;
	}
	if(netdev_get_info(dev,&info))return;
	if(info.flags&NETDEV_F_LOOPBACK){
		if(event->type==NETDEV_EVENT_ADD)ipv6_loopback_add(dev);
	}else if(info.type==ARPHRD_ETHER){
		if((info.flags&NETDEV_F_UP)&&event->type!=NETDEV_EVENT_CHANGE)
			(void)ipv6_link_local_ensure(dev);
		ipv6_maintenance_schedule(ipv6_config_next_deadline());
	}
}

static netdev_event_observer ipv6_observer={
	.name="ipv6",
	.event=ipv6_device_event,
};
REGISTER_NETDEV_EVENT_OBSERVER(ipv6,ipv6_observer);

static void ipv6_init(void){
	net_device*lo;
	int r;
	r=inet_network_register(&ipv6_inet_ops);
	if(r&&r!=EEXIST)log_warn("register IPv6 INET backend failed: %s",strerror(r));
	r=net_packet_handler_register(&ipv6_packet_handler);
	if(r&&r!=EEXIST)log_warn("register IPv6 packet handler failed: %s",strerror(r));
	if((lo=netdev_get_loopback())){
		ipv6_loopback_add(lo);
		netdev_put(lo);
	}
}
KERNEL_CONSTRUCTOR(ipv6_init);

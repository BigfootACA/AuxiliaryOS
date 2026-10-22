/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * DHCP-owned IPv4 address and route installation.
 */

#define TAG "dhcp-lease"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<net/route.h>
#include<netinet/in.h>
#include<kernel/net/ipv4.h>
#include "dhcp.h"

static uint32_t dhcp_classful_mask(uint32_t address){
	uint32_t host=ntohl(address);
	if(IN_CLASSA(host))return htonl(0xff000000U);
	if(IN_CLASSB(host))return htonl(0xffff0000U);
	return htonl(0xffffff00U);
}

void dhcp_lease_expire(const dhcp_action*action){
	ipv4_route_info route;
	if(action->default_route_owned&&action->router){
		memzero(&route,sizeof(route));
		route.ifindex=action->dev->ifindex;
		route.gateway=action->router;
		route.source=action->offered_address;
		route.flags=RTF_UP|RTF_GATEWAY;
		(void)ipv4_route_delete_owned(&route,action->lease_id);
	}
	if(action->address_owned)
		(void)ipv4_address_delete_owned(action->dev,action->offered_address,action->lease_id);
}

int dhcp_lease_configure(dhcp_action*action,ipv4_address_info*address){
	ipv4_route_info route;
	uint32_t broadcast;
	int r;
	if(!action->netmask)action->netmask=dhcp_classful_mask(action->offered_address);
	broadcast=htonl(ntohl(action->offered_address)|~ntohl(action->netmask));
	r=ipv4_address_claim(action->dev,action->offered_address,action->netmask,broadcast,action->lease_id);
	if(r)return r;
	action->address_owned=true;
	if(action->router){
		memzero(&route,sizeof(route));
		route.ifindex=action->dev->ifindex;
		route.gateway=action->router;
		route.source=action->offered_address;
		route.flags=RTF_UP|RTF_GATEWAY;
		r=ipv4_route_add_owned(&route,action->lease_id);
		if(!r)action->default_route_owned=true;
		else if(r!=EEXIST){
			(void)ipv4_address_delete_owned(action->dev,action->offered_address,action->lease_id);
			action->address_owned=false;
			return r;
		}
	}
	r=ipv4_address_get_exact(action->dev,action->offered_address,address);
	if(r){
		dhcp_lease_expire(action);
		action->address_owned=false;
		action->default_route_owned=false;
	}
	return r;
}

static void dhcp_route_init(
	ipv4_route_info*route,const dhcp_action*action,
	uint32_t source,uint32_t router
){
	memzero(route,sizeof(*route));
	route->ifindex=action->dev->ifindex;
	route->gateway=router;
	route->source=source;
	route->flags=RTF_UP|RTF_GATEWAY;
}

int dhcp_lease_reconfigure(dhcp_action*action,ipv4_address_info*address){
	ipv4_route_info old_route,new_route;
	uint32_t old_mask,new_mask,old_broadcast,new_broadcast;
	bool address_changed,route_changed,old_route_removed=false;
	bool new_address_claimed=false,new_route_added=false;
	int r;
	if(!action||!action->dev||!action->lease_id||!action->offered_address)return EINVAL;
	if(!action->previous_address_owned||!action->previous_address)return EADDRNOTAVAIL;
	old_mask=action->previous_netmask?:dhcp_classful_mask(action->previous_address);
	new_mask=action->netmask?:dhcp_classful_mask(action->offered_address);
	old_broadcast=htonl(ntohl(action->previous_address)|~ntohl(old_mask));
	new_broadcast=htonl(ntohl(action->offered_address)|~ntohl(new_mask));
	address_changed=action->offered_address!=action->previous_address;
	if(address_changed){
		r=ipv4_address_claim(
			action->dev,action->offered_address,new_mask,new_broadcast,
			action->lease_id
		);
		if(r)return r;
		new_address_claimed=true;
	}else{
		r=ipv4_address_update_owned(
			action->dev,action->offered_address,new_mask,new_broadcast,
			action->lease_id
		);
		if(r)return r;
	}
	if(action->previous_default_route_owned&&action->previous_router)
		dhcp_route_init(&old_route,action,action->previous_address,action->previous_router);
	else memzero(&old_route,sizeof(old_route));
	if(action->router)
		dhcp_route_init(&new_route,action,action->offered_address,action->router);
	else memzero(&new_route,sizeof(new_route));
	route_changed=action->previous_default_route_owned&&action->previous_router&&(
		!action->router||action->previous_router!=action->router||address_changed
	);
	if(route_changed){
		r=ipv4_route_delete_owned(&old_route,action->lease_id);
		if(r&&r!=ESRCH)goto rollback_address;
		old_route_removed=!r;
	}
	if(address_changed){
		r=ipv4_address_delete_owned(
			action->dev,action->previous_address,action->lease_id
		);
		if(r)goto rollback_route;
	}
	if(action->router&&(!action->previous_default_route_owned||route_changed)){
		r=ipv4_route_add_owned(&new_route,action->lease_id);
		if(r==EEXIST){
			action->default_route_owned=false;
			r=0;
		}else if(r)goto rollback_route;
		else new_route_added=true;
	}else action->default_route_owned=action->previous_default_route_owned;
	action->address_owned=true;
	if(!action->router)action->default_route_owned=false;
	r=ipv4_address_get_exact(action->dev,action->offered_address,address);
	if(r)goto rollback_route;
	return 0;

	rollback_route:
	if(new_route_added)(void)ipv4_route_delete_owned(&new_route,action->lease_id);
	rollback_address:
	// the old address first: the old route has it as its source, and is refused without it
	if(new_address_claimed){
		(void)ipv4_address_delete_owned(
			action->dev,action->offered_address,action->lease_id
		);
		(void)ipv4_address_claim(
			action->dev,action->previous_address,old_mask,old_broadcast,
			action->lease_id
		);
	}else (void)ipv4_address_update_owned(
		action->dev,action->previous_address,old_mask,old_broadcast,
		action->lease_id
	);
	/*
	 * Whether the lease still has its route is as it was, unless the old
	 * one was taken away and could not be put back: then it has none, and
	 * a renewal after adds it again rather than take it for there.
	 */
	action->default_route_owned=action->previous_default_route_owned;
	if(old_route_removed&&ipv4_route_add_owned(&old_route,action->lease_id))action->default_route_owned=false;
	return r?:EIO;
}

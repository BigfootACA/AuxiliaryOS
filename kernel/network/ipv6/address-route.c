/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 address and route configuration.
 */

#define TAG "ipv6-address-route"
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
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include "ipv6-private.h"

int ipv6_address_add_owned(
	net_device*dev,const struct in6_addr*address,uint8_t prefix_length,
	uint32_t flags,uint64_t owner,uint64_t preferred_until_ms,
	uint64_t valid_until_ms
){
	ipv6_address_entry*entry,*allocated;
	net_device_info info;
	if(unlikely(!dev||!address||prefix_length>128||ipv6_address_unspecified(address)||ipv6_address_multicast(address)))RET(EINVAL);
	if(unlikely(preferred_until_ms>valid_until_ms))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(ipv6_address_loopback(address)&&info.type!=ARPHRD_LOOPBACK))RET(EADDRNOTAVAIL);
	if(info.type==ARPHRD_ETHER)CHKRET(ipv6_interface_ensure(dev));
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated))RET(ENOMEM);
	allocated->dev=netdev_get(dev);
	if(unlikely(!allocated->dev)){
		free(allocated);
		RET(ENODEV);
	}
	allocated->owner=owner;
	allocated->address=*address;
	allocated->prefix_length=prefix_length;
	allocated->flags=flags;
	allocated->valid_until_ms=valid_until_ms;
	allocated->preferred_until_ms=preferred_until_ms;
	allocated->onlink=true;
	if(info.type==ARPHRD_ETHER&&!(info.flags&NETDEV_F_NOARP)){
		allocated->flags|=IPV6_ADDRESS_F_TENTATIVE;
		allocated->dad_next_ms=ipv6_now_ms();
	}
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&ipv6_address_equal(&entry->address,address))break;
	if(entry){
		spinlock_unlock(&ipv6_config_lock);
		netdev_put(allocated->dev);
		free(allocated);
		RET(EEXIST);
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
	spinlock_unlock(&ipv6_config_lock);
	return 0;
}

int ipv6_address_add(
	net_device*dev,const struct in6_addr*address,uint8_t prefix_length,
	uint32_t flags
){
	return ipv6_address_add_owned(dev,address,prefix_length,flags,0,
		IPV6_INFINITE_DEADLINE,IPV6_INFINITE_DEADLINE);
}

static int ipv6_address_remove(
	net_device*dev,const struct in6_addr*address,uint64_t owner,
	bool check_owner
){
	ipv6_address_entry**at,*entry;
	if(unlikely(!dev||!address))RET(EINVAL);
	spinlock_lock(&ipv6_config_lock);
	for(at=&ipv6_addresses;*at;at=&(*at)->next)
		if((*at)->dev==dev&&ipv6_address_equal(&(*at)->address,address)&&
		   (!check_owner||(*at)->owner==owner))break;
	if(!*at){
		spinlock_unlock(&ipv6_config_lock);
		RET(EADDRNOTAVAIL);
	}
	entry=*at;
	*at=entry->next;
	ipv6_address_count--;
	ipv6_route_clear_source_locked(dev,address);
	spinlock_unlock(&ipv6_config_lock);
	netdev_put(entry->dev);
	free(entry);
	return 0;
}

int ipv6_address_delete(net_device*dev,const struct in6_addr*address){
	return ipv6_address_remove(dev,address,0,false);
}

int ipv6_address_delete_owned(
	net_device*dev,const struct in6_addr*address,uint64_t owner
){
	if(unlikely(!owner))RET(EINVAL);
	return ipv6_address_remove(dev,address,owner,true);
}

int ipv6_address_get(net_device*dev,ipv6_address_info*info){
	ipv6_address_entry*entry;
	uint64_t now=ipv6_now_ms();
	if(unlikely(!dev||!info))RET(EINVAL);
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&!ipv6_deadline_expired(entry->valid_until_ms,now)){
			ipv6_address_fill(entry,info);
			break;
		}
	spinlock_unlock(&ipv6_config_lock);
	if(entry)return 0;
	return SETERR(EADDRNOTAVAIL);
}

int ipv6_address_get_exact(net_device*dev,const struct in6_addr*address,ipv6_address_info*info){
	ipv6_address_entry*entry;
	uint64_t now=ipv6_now_ms();
	if(unlikely(!dev||!address||!info))RET(EINVAL);
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&ipv6_address_equal(&entry->address,address)){
			if(ipv6_deadline_expired(entry->valid_until_ms,now))entry=NULL;
			else ipv6_address_fill(entry,info);
			break;
		}
	spinlock_unlock(&ipv6_config_lock);
	if(entry)return 0;
	return SETERR(EADDRNOTAVAIL);
}

bool ipv6_address_is_local(const struct in6_addr*address){
	ipv6_address_entry*entry;
	uint64_t now=ipv6_now_ms();
	bool found=false;
	if(!address)return false;
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_addresses;entry;entry=entry->next)
		if(ipv6_address_entry_usable(entry,now)&&ipv6_address_equal(&entry->address,address)){
			found=true;
			break;
		}
	spinlock_unlock(&ipv6_config_lock);
	return found;
}

bool ipv6_address_on_device(net_device*dev,const struct in6_addr*address){
	ipv6_address_entry*entry;
	uint64_t now=ipv6_now_ms();
	bool found=false;
	if(!dev||!address)return false;
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&ipv6_address_entry_usable(entry,now)&&ipv6_address_equal(&entry->address,address)){
			found=true;
			break;
		}
	spinlock_unlock(&ipv6_config_lock);
	return found;
}

ipv6_address_entry*ipv6_address_find_locked(net_device*dev,const struct in6_addr*address){
	ipv6_address_entry*entry;
	for(entry=ipv6_addresses;entry;entry=entry->next)
		if(entry->dev==dev&&ipv6_address_equal(&entry->address,address))
			return entry;
	return NULL;
}

int ipv6_link_local_ensure(net_device*dev){
	net_device_info info;
	struct in6_addr address={.s6_addr={0xfe,0x80}};
	struct in6_addr stale=IN6ADDR_ANY_INIT;
	ipv6_address_entry*entry;
	bool found=false;
	if(unlikely(!dev))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(info.type==ARPHRD_LOOPBACK)return 0;
	if(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN||!ethernet_address_valid(info.dev_addr))RET(EAFNOSUPPORT);
	CHKRET(ipv6_interface_ensure(dev));
	address.s6_addr[8]=info.dev_addr[0]^0x02;
	address.s6_addr[9]=info.dev_addr[1];
	address.s6_addr[10]=info.dev_addr[2];
	address.s6_addr[11]=0xff;
	address.s6_addr[12]=0xfe;
	address.s6_addr[13]=info.dev_addr[3];
	address.s6_addr[14]=info.dev_addr[4];
	address.s6_addr[15]=info.dev_addr[5];
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_addresses;entry;entry=entry->next){
		if(entry->dev!=dev||!ipv6_address_linklocal(&entry->address))continue;
		if(ipv6_address_equal(&entry->address,&address)){
			found=true;
			continue;
		}
		if((entry->flags&IPV6_ADDRESS_F_AUTOCONF)&&ipv6_address_unspecified(&stale))stale=entry->address;
	}
	spinlock_unlock(&ipv6_config_lock);
	if(!ipv6_address_unspecified(&stale))
		(void)ipv6_address_delete(dev,&stale);
	if(found)return 0;
	{
		int r=ipv6_address_add(
			dev,&address,64,IPV6_ADDRESS_F_PERMANENT|IPV6_ADDRESS_F_AUTOCONF
		);
		return r==EEXIST?0:r;
	}
}

int ipv6_autoconfigure_snapshot_devices(void){
	net_device_info*devices=NULL;
	size_t total=0,written=0;
	int r;
	CHKRET(netdev_snapshot(NULL,0,NULL,&total));
	if(total){
		devices=calloc(total,sizeof(*devices));
		if(unlikely(!devices))RET(ENOMEM);
	}
	r=netdev_snapshot(devices,total,&written,NULL);
	if(r){
		free(devices);
		return r;
	}
	for(size_t i=0;i<written;i++){
		net_device*dev;
		if(devices[i].type!=ARPHRD_ETHER)continue;
		if(!(dev=netdev_get_by_index(devices[i].ifindex)))continue;
		(void)ipv6_link_local_ensure(dev);
		netdev_put(dev);
	}
	free(devices);
	return 0;
}

int ipv6_address_snapshot(ipv6_address_info*out,size_t capacity,size_t*written,size_t*total){
	ipv6_address_entry*entry;
	uint64_t now=ipv6_now_ms();
	size_t used=0,count=0;
	if(unlikely(capacity&&!out))RET(EINVAL);
	(void)ipv6_autoconfigure_snapshot_devices();
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_addresses;entry;entry=entry->next){
		if(ipv6_deadline_expired(entry->valid_until_ms,now))continue;
		if(used<capacity)ipv6_address_fill(entry,&out[used++]);
		count++;
	}
	spinlock_unlock(&ipv6_config_lock);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

ipv6_address_entry*ipv6_source_for_target_locked(net_device*dev,const struct in6_addr*target){
	ipv6_address_entry*entry,*selected=NULL;
	uint64_t now=ipv6_now_ms();
	uint8_t best=0,scope=ipv6_multicast_scope(target);
	bool needs_link=ipv6_address_linklocal(target)||(scope&&scope<=2);
	for(unsigned pass=0;pass<2&&!selected;pass++)
		for(entry=ipv6_addresses;entry;entry=entry->next){
			uint8_t prefix;
			bool deprecated=ipv6_deadline_expired(
				entry->preferred_until_ms,now
			);
			if(entry->dev!=dev||!ipv6_address_entry_usable(entry,now)||deprecated!=(pass!=0))continue;
			if(needs_link!=ipv6_address_linklocal(&entry->address))continue;
			prefix=ipv6_prefix_match(
				target,&entry->address,entry->prefix_length
			)?entry->prefix_length:0;
			if(!selected||prefix>best){
				selected=entry;
				best=prefix;
			}
		}
	return selected;
}

static bool ipv6_gateway_reachable(net_device*dev,const struct in6_addr*gateway){
	ipv6_address_entry*address;
	uint64_t now=ipv6_now_ms();
	bool found=false;
	spinlock_lock(&ipv6_config_lock);
	for(address=ipv6_addresses;address;address=address->next)
		if(
			address->dev==dev&&ipv6_address_entry_usable(address,now)&&
			ipv6_prefix_match(gateway,&address->address,address->prefix_length)&&!ipv6_address_equal(gateway,&address->address)
		){
			found=true;
			break;
		}
	spinlock_unlock(&ipv6_config_lock);
	return found;
}

static net_device*ipv6_route_device(const ipv6_route_info*route){
	net_device*dev=NULL;
	if(route->ifindex)dev=netdev_get_by_index(route->ifindex);
	else if(route->name[0])dev=netdev_get_by_name(route->name);
	else{
		ipv6_address_entry*address;
		const struct in6_addr*target=ipv6_address_unspecified(&route->gateway)?
			&route->destination:&route->gateway;
		spinlock_lock(&ipv6_config_lock);
		for(address=ipv6_addresses;address;address=address->next)
			if(ipv6_prefix_match(target,&address->address,address->prefix_length)){
				dev=netdev_get(address->dev);
				break;
			}
		spinlock_unlock(&ipv6_config_lock);
	}
	return dev;
}

int ipv6_route_add_owned(
	const ipv6_route_info*route,uint64_t owner,uint64_t valid_until_ms
){
	ipv6_route_entry*entry,*allocated;
	net_device*dev;
	net_device_info info;
	bool gateway;
	if(unlikely(!route||route->prefix_length>128||!ipv6_prefix_canonical(&route->destination,route->prefix_length)))
		RET(EINVAL);
	gateway=!ipv6_address_unspecified(&route->gateway);
	if(unlikely(gateway!=has_bit(route->flags,RTF_GATEWAY)||ipv6_address_multicast(&route->gateway)))RET(EINVAL);
	if(unlikely(!(route->flags&RTF_UP)))RET(EINVAL);
	if(!(dev=ipv6_route_device(route)))return errno?:ENODEV;
	if((gateway||ipv6_address_linklocal(&route->destination))&&!route->ifindex&&!route->name[0]){
		netdev_put(dev);
		RET(EINVAL);
	}
	(void)ipv6_link_local_ensure(dev);
	if(
		(!ipv6_address_unspecified(&route->source)&&!ipv6_address_on_device(dev,&route->source))||
		(gateway&&!ipv6_gateway_reachable(dev,&route->gateway))
	){
		netdev_put(dev);
		RET(EADDRNOTAVAIL);
	}
	if(netdev_get_info(dev,&info)!=0){
		netdev_put(dev);
		return errno?:ENODEV;
	}
	if(route->mtu&&(route->mtu<IPV6_MIN_MTU||route->mtu>info.mtu)){
		netdev_put(dev);
		RET(EINVAL);
	}
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated)){
		netdev_put(dev);
		RET(ENOMEM);
	}
	allocated->dev=dev;
	allocated->owner=owner;
	allocated->destination=route->destination;
	allocated->gateway=route->gateway;
	allocated->source=route->source;
	allocated->prefix_length=route->prefix_length;
	allocated->metric=route->metric;
	allocated->mtu=route->mtu;
	allocated->flags=route->flags;
	allocated->expires_at_ms=valid_until_ms;
	if(valid_until_ms!=IPV6_INFINITE_DEADLINE)allocated->flags|=RTF_EXPIRES;
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_routes;entry;entry=entry->next)
		if(
			entry->dev==dev&&entry->prefix_length==route->prefix_length&&entry->metric==route->metric&&
			ipv6_address_equal(&entry->destination,&route->destination)&&ipv6_address_equal(&entry->gateway,&route->gateway)
		)break;
	if(entry||ipv6_route_count>=IPV6_ROUTE_MAX){
		spinlock_unlock(&ipv6_config_lock);
		netdev_put(dev);
		free(allocated);
		RET(entry?EEXIST:ENOSPC);
	}
	allocated->next=ipv6_routes;
	ipv6_routes=allocated;
	ipv6_route_count++;
	spinlock_unlock(&ipv6_config_lock);
	return 0;
}

int ipv6_route_add(const ipv6_route_info*route){
	return ipv6_route_add_owned(route,0,IPV6_INFINITE_DEADLINE);
}

static int ipv6_route_remove(
	const ipv6_route_info*route,uint64_t owner,bool check_owner
){
	ipv6_route_entry**at,*entry;
	if(unlikely(!route||route->prefix_length>128||!ipv6_prefix_canonical(&route->destination,route->prefix_length)))
		RET(EINVAL);
	spinlock_lock(&ipv6_config_lock);
	for(at=&ipv6_routes;*at;at=&(*at)->next){
		ipv6_route_entry*candidate=*at;
		if(
			candidate->prefix_length!=route->prefix_length||!ipv6_address_equal(&candidate->destination,&route->destination)||
			!ipv6_address_equal(&candidate->gateway,&route->gateway)
		)continue;
		if(check_owner&&candidate->owner!=owner)continue;
		if(route->ifindex&&candidate->dev->ifindex!=route->ifindex)continue;
		if(route->name[0]&&strcmp(candidate->dev->name,route->name))continue;
		break;
	}
	if(!*at){
		spinlock_unlock(&ipv6_config_lock);
		RET(ESRCH);
	}
	entry=*at;
	*at=entry->next;
	ipv6_route_count--;
	spinlock_unlock(&ipv6_config_lock);
	netdev_put(entry->dev);
	free(entry);
	return 0;
}

int ipv6_route_delete(const ipv6_route_info*route){
	return ipv6_route_remove(route,0,false);
}

int ipv6_route_delete_owned(
	const ipv6_route_info*route,uint64_t owner
){
	if(unlikely(!owner))RET(EINVAL);
	return ipv6_route_remove(route,owner,true);
}

static void ipv6_route_fill(const ipv6_route_entry*entry,ipv6_route_info*info){
	net_device_info device;
	memzero(info,sizeof(*info));
	if(netdev_get_info(entry->dev,&device)==0){
		strlcpy(info->name,device.name,sizeof(info->name));
		info->ifindex=device.ifindex;
	}
	info->destination=entry->destination;
	info->gateway=entry->gateway;
	info->source=entry->source;
	info->prefix_length=entry->prefix_length;
	info->metric=entry->metric;
	info->mtu=entry->mtu;
	info->flags=entry->flags;
	info->lifetime=ipv6_lifetime_remaining(
		entry->expires_at_ms,ipv6_now_ms()
	);
}

static void ipv6_connected_route_fill(const ipv6_address_entry*address,ipv6_route_info*info,uint64_t now){
	net_device_info device;
	memzero(info,sizeof(*info));
	if(netdev_get_info(address->dev,&device)==0){
		strlcpy(info->name,device.name,sizeof(info->name));
		info->ifindex=device.ifindex;
	}
	ipv6_prefix_apply(&info->destination,&address->address,address->prefix_length);
	info->source=address->address;
	info->prefix_length=address->prefix_length;
	info->flags=RTF_UP;
	info->lifetime=ipv6_lifetime_remaining(address->valid_until_ms,now);
	info->connected=true;
}

int ipv6_route_snapshot(ipv6_route_info*out,size_t capacity,size_t*written,size_t*total){
	ipv6_address_entry*address;
	ipv6_route_entry*route;
	uint64_t now=ipv6_now_ms();
	size_t used=0,count=0;
	if(unlikely(capacity&&!out))RET(EINVAL);
	(void)ipv6_autoconfigure_snapshot_devices();
	spinlock_lock(&ipv6_config_lock);
	for(address=ipv6_addresses;address;address=address->next){
		if(ipv6_deadline_expired(address->valid_until_ms,now)||(address->flags&IPV6_ADDRESS_F_DADFAILED)||!address->onlink)
			continue;
		if(used<capacity)ipv6_connected_route_fill(address,&out[used++],now);
		count++;
	}
	for(route=ipv6_routes;route;route=route->next){
		if(ipv6_deadline_expired(route->expires_at_ms,now))continue;
		if(used<capacity)ipv6_route_fill(route,&out[used++]);
		count++;
	}
	spinlock_unlock(&ipv6_config_lock);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

int ipv6_interface_read(net_device*dev,ipv6_interface_view*view){
	if(!dev||!view)RET(EINVAL);
	view->address_count=view->route_count=view->dns_count=0;
	spinlock_lock(&ipv6_config_lock);
	uintn_t flags=spinlock_lock_irqsave(&dev->lock);
	bool registered=dev->registered;
	view->incarnation=dev->incarnation;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	if(!registered){
		spinlock_unlock(&ipv6_config_lock);
		RET(ENODEV);
	}
	uint64_t now=ipv6_now_ms();
	ipv6_interface_entry*interface=ipv6_interface_find_locked(dev);
	view->automatic=!interface||interface->accept_ra;
	view->dad_transmits=IPV6_DAD_TRANSMITS;
	if(view->addresses||view->routes)for(ipv6_address_entry*a=ipv6_addresses;a;a=a->next){
		if(a->dev!=dev||!ipv6_address_entry_usable(a,now))continue;
		if(view->addresses){
			size_t i=view->address_count++;
			if(i<view->address_capacity)ipv6_address_fill(a,&view->addresses[i]);
		}
		if(view->routes&&a->onlink){
			size_t i=view->route_count++;
			if(i<view->route_capacity)ipv6_connected_route_fill(a,&view->routes[i],now);
		}
	}
	if(view->routes)for(ipv6_route_entry*r=ipv6_routes;r;r=r->next){
		if(r->dev!=dev||ipv6_deadline_expired(r->expires_at_ms,now))continue;
		size_t i=view->route_count++;
		if(i<view->route_capacity)ipv6_route_fill(r,&view->routes[i]);
	}
	if(view->dns)for(ipv6_dns_entry*d=ipv6_dns_servers;d;d=d->next){
		if(d->dev!=dev||ipv6_deadline_expired(d->expires_at_ms,now))continue;
		size_t i=view->dns_count++;
		if(i<view->dns_capacity)view->dns[i]=d->server;
	}
	spinlock_unlock(&ipv6_config_lock);
	return 0;
}

ipv6_pmtu_entry*ipv6_pmtu_find_locked(net_device*dev,const struct in6_addr*destination,uint64_t now){
	ipv6_pmtu_entry*entry;
	for(entry=ipv6_pmtus;entry;entry=entry->next)
		if(entry->dev==dev&&entry->expires_at_ms>now&&ipv6_address_equal(&entry->destination,destination))return entry;
	return NULL;
}

void ipv6_pmtu_entries_free(ipv6_pmtu_entry*entries){
	ipv6_pmtu_entry*entry;
	while(entries){
		entry=entries;
		entries=entry->next;
		netdev_put(entry->dev);
		free(entry);
	}
}

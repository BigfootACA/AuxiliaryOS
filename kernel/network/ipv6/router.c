/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 router advertisements, DNS configuration, and ICMPv6 output.
 */

#define TAG "ipv6-router"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/route.h>
#include<netinet/in.h>
#include<netinet/icmp6.h>
#include<linux/if_ether.h>
#include<linux/ipv6.h>
#include<linux/ipv6_route.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include "ipv6-private.h"

static int ipv6_default_router_update(
	net_device*dev,const struct in6_addr*router,uint16_t lifetime,
	uint8_t preference,uint32_t mtu
){
	static const struct in6_addr unspecified=IN6ADDR_ANY_INIT;
	ipv6_route_entry*entry,*allocated=NULL,*removed=NULL;
	uint64_t now=ipv6_now_ms();
	uint32_t metric=IP6_RT_PRIO_ADDRCONF;
	unsigned priority=0;
	ipv6_interface_entry*interface;
	if(unlikely(!dev||!router||!ipv6_address_linklocal(router)))RET(EINVAL);
	if(lifetime){
		allocated=zalloc(sizeof(*allocated));
		if(unlikely(!allocated))RET(ENOMEM);
		allocated->dev=netdev_get(dev);
		if(unlikely(!allocated->dev)){
			free(allocated);
			RET(ENODEV);
		}
		allocated->gateway=*router;
		allocated->router_preference=preference==1?2:preference==3?0:1;
		allocated->mtu=mtu;
		allocated->flags=RTF_UP|RTF_GATEWAY|RTF_DEFAULT|
			RTF_ADDRCONF|RTF_EXPIRES;
		allocated->expires_at_ms=ipv6_lifetime_deadline(now,lifetime);
	}
	spinlock_lock(&ipv6_config_lock);
	interface=ipv6_interface_find_locked(dev);
	if(interface&&interface->default_metric_set){
		metric=interface->default_metric;
		priority=interface->default_priority;
		if(!interface->accept_ra||!interface->accept_ra_default)lifetime=0;
	}else if(preference==1)metric/=2;
	else if(preference==3)metric*=2;
	if(allocated){
		allocated->metric=metric;
		allocated->priority=priority;
	}
	entry=ipv6_addrconf_route_find_locked(
		dev,&unspecified,0,router,RTF_ADDRCONF|RTF_DEFAULT
	);
	if(!lifetime){
		if(entry){
			for(ipv6_route_entry**at=&ipv6_routes;*at;at=&(*at)->next)
				if(*at==entry){
					*at=entry->next;
					break;
				}
			ipv6_route_count--;
			removed=entry;
		}
	}else if(entry){
		entry->source=allocated->source;
		entry->metric=metric;
		entry->priority=priority;
		entry->router_preference=allocated->router_preference;
		entry->mtu=mtu;
		entry->flags=allocated->flags;
		entry->expires_at_ms=allocated->expires_at_ms;
		ipv6_maintenance_schedule(entry->expires_at_ms);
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

static int ipv6_dns_update(
	net_device*dev,const struct in6_addr*router,
	const struct in6_addr*server,uint32_t lifetime
){
	ipv6_dns_entry*entry,*allocated=NULL,*removed=NULL;
	uint64_t now=ipv6_now_ms();
	if(unlikely(!dev||!router||!server||ipv6_address_unspecified(server)||ipv6_address_multicast(server)))RET(EINVAL);
	if(lifetime){
		allocated=zalloc(sizeof(*allocated));
		if(unlikely(!allocated))RET(ENOMEM);
		allocated->dev=netdev_get(dev);
		if(unlikely(!allocated->dev)){
			free(allocated);
			RET(ENODEV);
		}
		allocated->server=*server;
		allocated->router=*router;
		allocated->expires_at_ms=ipv6_lifetime_deadline(now,lifetime);
	}
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_dns_servers;entry;entry=entry->next)
		if(entry->dev==dev&&ipv6_address_equal(&entry->server,server)&&ipv6_address_equal(&entry->router,router))break;
	if(!lifetime){
		if(entry){
			for(ipv6_dns_entry**at=&ipv6_dns_servers;*at;at=&(*at)->next)
				if(*at==entry){
					*at=entry->next;
					break;
				}
			ipv6_dns_count--;
			removed=entry;
		}
	}else if(entry){
		entry->expires_at_ms=allocated->expires_at_ms;
		ipv6_maintenance_schedule(entry->expires_at_ms);
	}
	else if(ipv6_dns_count<IPV6_DNS_MAX){
		allocated->next=ipv6_dns_servers;
		ipv6_dns_servers=allocated;
		ipv6_dns_count++;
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

int ipv6_dns_snapshot(
	ipv6_dns_info*out,size_t capacity,size_t*written,size_t*total
){
	ipv6_dns_entry*entry;
	uint64_t now=ipv6_now_ms();
	size_t used=0,count=0;
	if(unlikely(capacity&&!out))RET(EINVAL);
	spinlock_lock(&ipv6_config_lock);
	for(entry=ipv6_dns_servers;entry;entry=entry->next){
		net_device_info device;
		if(ipv6_deadline_expired(entry->expires_at_ms,now))continue;
		if(used<capacity){
			ipv6_dns_info*info=&out[used++];
			memzero(info,sizeof(*info));
			if(netdev_get_info(entry->dev,&device)==0){
				strlcpy(info->name,device.name,sizeof(info->name));
				info->ifindex=device.ifindex;
			}
			info->server=entry->server;
			info->lifetime=ipv6_lifetime_remaining(
				entry->expires_at_ms,now
			);
		}
		count++;
	}
	spinlock_unlock(&ipv6_config_lock);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

typedef struct ipv6_ra_options{
	const uint8_t*source_hardware;
	uint32_t mtu;
	bool has_mtu;
}ipv6_ra_options;

static int ipv6_ra_validate_options(
	const uint8_t*options,size_t length,ipv6_ra_options*result
){
	if(unlikely((!options&&length)||!result))RET(EINVAL);
	memzero(result,sizeof(*result));
	while(length){
		size_t option_length;
		if(length<sizeof(struct nd_opt_hdr)||!options[1])RET(EPROTO);
		option_length=(size_t)options[1]*8U;
		if(option_length>length)RET(EPROTO);
		switch(options[0]){
			case ND_OPT_SOURCE_LINKADDR:
				if(option_length!=8||result->source_hardware)RET(EPROTO);
				result->source_hardware=options+2;
				break;
			case ND_OPT_PREFIX_INFORMATION:{
				const struct nd_opt_prefix_info*prefix=(const void*)options;
				struct in6_addr prefix_address;
				bool invalid;
				memcpy(
					&prefix_address,(const uint8_t*)prefix+
						offsetof(struct nd_opt_prefix_info,nd_opt_pi_prefix),
					sizeof(prefix_address)
				);
				invalid=option_length!=sizeof(*prefix)||prefix->nd_opt_pi_prefix_len>128;
				invalid|=ipv6_read_be32(
					(const uint8_t*)prefix+offsetof(struct nd_opt_prefix_info,nd_opt_pi_preferred_time)
				)>ipv6_read_be32(
					(const uint8_t*)prefix+offsetof(struct nd_opt_prefix_info,nd_opt_pi_valid_time)
				);
				invalid|=ipv6_address_multicast(&prefix_address)||ipv6_address_linklocal(&prefix_address);
				if(invalid)RET(EPROTO);
				break;
			}
			case ND_OPT_MTU:{
				const struct nd_opt_mtu*mtu=(const void*)options;
				if(option_length!=sizeof(*mtu)||result->has_mtu)RET(EPROTO);
				result->mtu=ipv6_read_be32(
					(const uint8_t*)mtu+offsetof(struct nd_opt_mtu,nd_opt_mtu_mtu)
				);
				result->has_mtu=true;
				break;
			}
			case ND_OPT_RDNSS:
				if(option_length<sizeof(struct nd_opt_rdnss)+sizeof(struct in6_addr)||(option_length-sizeof(struct nd_opt_rdnss))%sizeof(struct in6_addr))RET(EPROTO);
				break;
			default:break;
		}
		options+=option_length;
		length-=option_length;
	}
	return 0;
}

static int ipv6_ra_apply_options(
	net_device*dev,const struct in6_addr*router,
	const uint8_t*options,size_t length,uint32_t mtu,bool autoconf
){
	while(length){
		size_t option_length=(size_t)options[1]*8U;
		if(options[0]==ND_OPT_PREFIX_INFORMATION){
			const struct nd_opt_prefix_info*prefix=(const void*)options;
			struct in6_addr canonical,prefix_address;
			uint32_t valid=ipv6_read_be32(
				(const uint8_t*)prefix+offsetof(struct nd_opt_prefix_info,nd_opt_pi_valid_time)
			);
			uint32_t preferred=ipv6_read_be32(
				(const uint8_t*)prefix+offsetof(struct nd_opt_prefix_info,nd_opt_pi_preferred_time)
			);
			bool onlink=has_bit(
				prefix->nd_opt_pi_flags_reserved,ND_OPT_PI_FLAG_ONLINK
			);
			bool prefix_auto=has_bit(
				prefix->nd_opt_pi_flags_reserved,ND_OPT_PI_FLAG_AUTO
			);
			int r;
			memcpy(
				&prefix_address,(const uint8_t*)prefix+
					offsetof(struct nd_opt_prefix_info,nd_opt_pi_prefix),
				sizeof(prefix_address)
			);
			ipv6_prefix_apply(
				&canonical,&prefix_address,
				prefix->nd_opt_pi_prefix_len
			);
			if(onlink){
				r=ipv6_prefix_route_update(
					dev,&canonical,prefix->nd_opt_pi_prefix_len,
					true,valid,mtu
				);
				if(r)return r;
			}
			if(autoconf&&prefix_auto&&
			   prefix->nd_opt_pi_prefix_len==64){
				r=ipv6_slaac_address_update(
					dev,&canonical,64,false,valid,preferred
				);
				if(r)return r;
			}
		}else if(options[0]==ND_OPT_RDNSS){
			const struct nd_opt_rdnss*rdnss=(const void*)options;
			uint32_t lifetime=ipv6_read_be32(
				(const uint8_t*)rdnss+offsetof(struct nd_opt_rdnss,nd_opt_rdnss_lifetime)
			);
			size_t count=(option_length-sizeof(*rdnss))/sizeof(struct in6_addr);
			for(size_t i=0;i<count;i++){
				struct in6_addr server;
				memcpy(
					&server,(const uint8_t*)rdnss+sizeof(*rdnss)+
						i*sizeof(server),sizeof(server)
				);
				int r=ipv6_dns_update(
					dev,router,&server,lifetime
				);
				if(r==EINVAL)continue;
				if(r)return r;
			}
		}
		options+=option_length;
		length-=option_length;
	}
	return 0;
}

int ipv6_ra_input(
	net_device*dev,const struct ipv6hdr*ip,const void*payload,size_t length,
	const net_packet_info*packet_info
){
	struct nd_router_advert advertisement;
	const uint8_t*wire_hardware=NULL;
	ipv6_interface_entry*interface;
	ipv6_ra_options options;
	net_device_info device;
	uint16_t router_lifetime;
	uint8_t preference;
	uint32_t mtu;
	bool learned=false;
	bool accept_ra,autoconf,accept_ra_default;
	int r;
	if(unlikely(!dev||!ip||!payload))RET(EINVAL);
	if(unlikely(length<sizeof(advertisement)))RET(EPROTO);
	memcpy(&advertisement,payload,sizeof(advertisement));
	if(
		unlikely(
			advertisement.nd_ra_type!=ND_ROUTER_ADVERT||
			advertisement.nd_ra_code!=0||ip->hop_limit!=255||
			!ipv6_address_linklocal(&ip->saddr)||
			!(ipv6_address_link_all_nodes(&ip->daddr)||
			(!ipv6_address_multicast(&ip->daddr)&&ipv6_address_on_device(dev,&ip->daddr)))||
			ipv6_address_is_local(&ip->saddr)
		)
	)RET(EPROTO);
	CHKRET(netdev_get_info(dev,&device));
	if(packet_info&&packet_info->source_address_length==ETH_ALEN)
		wire_hardware=packet_info->source_address;
	CHKRET(ipv6_ra_validate_options(
		(const uint8_t*)payload+sizeof(advertisement),
		length-sizeof(advertisement),&options
	));
	if(
		options.source_hardware&&
		(!ethernet_address_valid(options.source_hardware)||
		(wire_hardware&&memcmp(
			options.source_hardware,wire_hardware,ETH_ALEN
		)))
	)RET(EPROTO);
	if(wire_hardware&&!ethernet_address_valid(wire_hardware))RET(EPROTO);
	mtu=device.mtu;
	if(options.has_mtu&&options.mtu>=IPV6_MIN_MTU&&options.mtu<=device.mtu)
		mtu=options.mtu;
	CHKRET(ipv6_interface_ensure(dev));
	spinlock_lock(&ipv6_config_lock);
	interface=ipv6_interface_find_locked(dev);
	if(interface){
		accept_ra=interface->accept_ra;
		autoconf=interface->autoconf;
		accept_ra_default=interface->accept_ra_default;
		interface->ra_received=true;
		if(advertisement.nd_ra_curhoplimit)
			interface->hop_limit=advertisement.nd_ra_curhoplimit;
		interface->mtu=mtu;
	}else accept_ra=autoconf=accept_ra_default=true;
	spinlock_unlock(&ipv6_config_lock);
	if(options.source_hardware||wire_hardware)
		learned=ipv6_neighbor_learn(
			dev,&ip->saddr,options.source_hardware?:wire_hardware
		);
	if(learned)ipv6_pending_flush(dev,&ip->saddr);
	if(!accept_ra)return 0;
	router_lifetime=ntohs(advertisement.nd_ra_router_lifetime);
	preference=(advertisement.nd_ra_flags_reserved>>3)&3U;
	if(preference==2)preference=0;
	CHKRET(ipv6_default_router_update(dev,&ip->saddr,
		accept_ra_default?router_lifetime:0,preference,mtu));
	r=ipv6_ra_apply_options(
		dev,&ip->saddr,(const uint8_t*)payload+sizeof(advertisement),
		length-sizeof(advertisement),mtu,autoconf
	);
	if(r)return SETERR(r);
	return 0;
}

bool ipv6_destination_input_local(
	net_device*dev,const struct in6_addr*destination
){
	if(ipv6_address_multicast(destination))
		return ipv6_address_all_nodes(destination)||
			ipv6_solicited_node_for_device(dev,destination);
	if(dev&&ipv6_address_is_local(destination)&&
		(__atomic_load_n(&dev->flags,__ATOMIC_ACQUIRE)&NETDEV_F_LOOPBACK))
		return true;
	if(ipv6_address_linklocal(destination))
		return ipv6_address_on_device(dev,destination);
	return ipv6_address_is_local(destination);
}

int ipv6_icmp_output_flow(
	inet_flow*flow,const void*payload,size_t length,
	uint8_t hop_limit,bool nonblock,bool dont_route
){
	struct icmp6_hdr*header;
	inet_route route;
	uint8_t*message;
	uint16_t checksum;
	int r;
	if(unlikely(!flow||!payload||length<sizeof(*header)))RET(EINVAL);
	if(unlikely(length>UINT16_MAX))RET(EMSGSIZE);
	message=malloc(length);
	if(unlikely(!message))RET(ENOMEM);
	memcpy(message,payload,length);
	header=(struct icmp6_hdr*)message;
	header->icmp6_cksum=0;
	if((r=inet_flow_route(flow,&route,dont_route))!=0)goto done;
	if(length>route.transport_mtu){
		r=EMSGSIZE;
		goto done;
	}
	r=inet_flow_checksum(
		flow,IPPROTO_ICMPV6,message,length,&checksum
	);
	if(r)goto done;
	header->icmp6_cksum=checksum;
	r=inet_flow_output(
		flow,IPPROTO_ICMPV6,message,length,hop_limit,nonblock,false,dont_route
	);
	done:
	free(message);
	if(r)return SETERR(r);
	return 0;
}

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * UDP IPv4 and IPv6 multicast socket state.
 */

#define TAG "udp-multicast"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include "udp-private.h"

static int udp_multicast_option_write(
	socket_buffer*value,socklen_t*length,const void*data,size_t size
){
	size_t copy;
	if(unlikely(!value||!length||(!data&&size)))RET(EINVAL);
	copy=MIN((size_t)*length,size);
	if(copy&&socket_buffer_write(value,0,data,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

static net_device*udp_multicast_device_by_ipv4(uint32_t address){
	ipv4_address_info*addresses;
	size_t written=0,total=0;
	net_device*dev=NULL;
	if(!address)return NULL;
	if(ipv4_address_snapshot(NULL,0,&written,&total)!=0||!total)
		return NULL;
	if(total>SIZE_MAX/sizeof(*addresses))return NULL;
	addresses=malloc(total*sizeof(*addresses));
	if(!addresses)return NULL;
	if(ipv4_address_snapshot(addresses,total,&written,&total)!=0){
		free(addresses);
		return NULL;
	}
	for(size_t i=0;i<written;i++)
		if(addresses[i].address==address)
			dev=netdev_get_by_index(addresses[i].ifindex);
	free(addresses);
	if(dev)return dev;
	SETERR(EADDRNOTAVAIL);
	return NULL;
}

static net_device*udp_multicast_default_device(
	udp_endpoint*endpoint,const inet_address*group
){
	net_device*dev=NULL;
	uint32_t ifindex=0;
	if(unlikely(!endpoint||!group))EPRET(EINVAL);
	spinlock_lock(&endpoint->lock);
	(void)udp_endpoint_ifindex_locked(endpoint,&ifindex);
	spinlock_unlock(&endpoint->lock);
	if(ifindex)return netdev_get_by_index(ifindex);
	if(group->family==AF_INET){
		uint32_t source,next_hop;
		if(ipv4_route_resolve(
			group->addr.v4,0,&dev,&source,&next_hop
		)==0)return dev;
		{
			ipv4_address_info*addresses;
			size_t written=0,total=0;
			if(ipv4_address_snapshot(NULL,0,&written,&total)==0&&total&&
				total<=SIZE_MAX/sizeof(*addresses)&&
				(addresses=malloc(total*sizeof(*addresses)))){
				if(ipv4_address_snapshot(addresses,total,&written,&total)==0)
					for(size_t i=0;i<written;i++){
						dev=netdev_get_by_index(addresses[i].ifindex);
						if(dev)break;
					}
				free(addresses);
			}
		}
	}else if(group->family==AF_INET6){
		struct in6_addr destination,source,next_hop;
		memcpy(destination.s6_addr,group->addr.v6,sizeof(destination.s6_addr));
		if(ipv6_route_resolve(
			&destination,0,&dev,&source,&next_hop
		)==0)return dev;
		{
			ipv6_address_info*addresses;
			size_t written=0,total=0;
			if(ipv6_address_snapshot(NULL,0,&written,&total)==0&&total&&
				total<=SIZE_MAX/sizeof(*addresses)&&
				(addresses=malloc(total*sizeof(*addresses)))){
				if(ipv6_address_snapshot(addresses,total,&written,&total)==0)
					for(size_t i=0;i<written;i++){
						dev=netdev_get_by_index(addresses[i].ifindex);
						if(dev)break;
					}
				free(addresses);
			}
		}
	}
	return dev;
}

static int udp_multicast_device_validate(
	net_device*dev,const inet_address*group
){
	net_device_info info;
	if(unlikely(!dev||!group))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(!(info.flags&NETDEV_F_MULTICAST)&&!(info.flags&NETDEV_F_LOOPBACK))
		RET(EOPNOTSUPP);
	return 0;
}

static int udp_multicast_membership_parse(
	udp_endpoint*endpoint,const socket_buffer*value,
	inet_address*group,net_device**device
){
	net_device*dev=NULL;
	uint32_t ifindex=0;
	int r=0;
	if(unlikely(!endpoint||!value||!group||!device))RET(EINVAL);
	*device=NULL;
	if(endpoint->owner->domain==AF_INET){
		struct ip_mreqn request={0};
		if(value->length>=sizeof(request)){
			if(socket_buffer_read(value,0,&request,sizeof(request))!=0)
				RET(EFAULT);
			if(unlikely(request.imr_ifindex<0))RET(EINVAL);
			ifindex=(uint32_t)request.imr_ifindex;
		}else if(value->length>=sizeof(struct ip_mreq)){
			struct ip_mreq legacy;
			if(socket_buffer_read(value,0,&legacy,sizeof(legacy))!=0)
				RET(EFAULT);
			request.imr_multiaddr=legacy.imr_multiaddr;
			request.imr_address=legacy.imr_interface;
		}else RET(EINVAL);
		inet_address_set_ipv4(group,request.imr_multiaddr.s_addr);
		if(unlikely(!inet_address_is_multicast(group)))RET(EINVAL);
		if(ifindex)dev=netdev_get_by_index(ifindex);
		else if(request.imr_address.s_addr)
			dev=udp_multicast_device_by_ipv4(request.imr_address.s_addr);
	}else if(endpoint->owner->domain==AF_INET6){
		struct ipv6_mreq request;
		if(value->length<sizeof(request))RET(EINVAL);
		if(socket_buffer_read(value,0,&request,sizeof(request))!=0)
			RET(EFAULT);
		if(unlikely(request.ipv6mr_ifindex<0))RET(EINVAL);
		inet_address_set_ipv6(group,request.ipv6mr_multiaddr.s6_addr);
		if(unlikely(!inet_address_is_multicast(group)))RET(EINVAL);
		ifindex=(uint32_t)request.ipv6mr_ifindex;
		if(ifindex)dev=netdev_get_by_index(ifindex);
	}else RET(EAFNOSUPPORT);
	if(!dev){
		spinlock_lock(&endpoint->lock);
		for(udp_membership*membership=endpoint->memberships;membership;membership=membership->next)
			if(inet_address_equal(&membership->group,group)){
				dev=netdev_get(membership->dev);
				break;
			}
		if(!dev&&endpoint->owner->domain==AF_INET)
			ifindex=endpoint->multicast_ifindex_v4;
		else if(!dev&&endpoint->owner->domain==AF_INET6)
			ifindex=endpoint->multicast_ifindex_v6;
		spinlock_unlock(&endpoint->lock);
		if(!dev&&ifindex)dev=netdev_get_by_index(ifindex);
	}
	if(!dev)dev=udp_multicast_default_device(endpoint,group);
	if(!dev)return errno?:ENODEV;
	if((r=udp_multicast_device_validate(dev,group))!=0){
		netdev_put(dev);
		return SETERR(r);
	}
	*device=dev;
	return 0;
}

bool udp_endpoint_multicast_match_locked(
	const udp_endpoint*endpoint,net_device*dev,const inet_address*group
){
	udp_membership*membership;
	if(!endpoint||!dev||!group)return false;
	for(membership=endpoint->memberships;membership;membership=membership->next)
		if(membership->dev==dev&&inet_address_equal(&membership->group,group))
			return true;
	return false;
}

bool udp_multicast_joined(net_device*dev,const inet_address*group){
	udp_endpoint*endpoint;
	bool joined=false;
	if(unlikely(!dev||!group||!inet_address_is_multicast(group)))return false;
	spinlock_lock(&udp_table_lock);
	for(endpoint=udp_registry;endpoint&&!joined;endpoint=endpoint->registry_next){
		spinlock_lock(&endpoint->lock);
		joined=!endpoint->closed&&
			udp_endpoint_multicast_match_locked(endpoint,dev,group);
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&udp_table_lock);
	return joined;
}

int udp_multicast_membership(
	socket*sock,const socket_buffer*value,bool add
){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	udp_membership**at,*membership=NULL,*allocated=NULL;
	inet_address group;
	net_device*dev=NULL;
	int r=0;
	if(unlikely(!endpoint||!value))RET(EINVAL);
	CHKRET(udp_multicast_membership_parse(endpoint,value,&group,&dev));
	if(add&&unlikely(!(allocated=zalloc(sizeof(*allocated))))){
		netdev_put(dev);
		RET(ENOMEM);
	}
	if((r=mutex_lock(&endpoint->state_lock))!=0)goto done;
	spinlock_lock(&endpoint->lock);
	for(at=&endpoint->memberships;*at;at=&(*at)->next)
		if((*at)->dev==dev&&inet_address_equal(&(*at)->group,&group))break;
	if(endpoint->closed)r=EBADF;
	else if(add&&*at)r=EADDRINUSE;
	else if (add && endpoint->multicast_memberships >= UDP_MULTICAST_MAX)
		r = ENOBUFS;
	else if(!add&&!*at)r=EADDRNOTAVAIL;
	else if(!add){
		membership=*at;
		*at=membership->next;
		membership->next=NULL;
		if (endpoint->multicast_memberships)
			endpoint->multicast_memberships--;
	}
	spinlock_unlock(&endpoint->lock);
	if(!r&&add){
		if((r=netdev_change_rx_mode(dev,NETDEV_F_ALLMULTI,1))==0){
			uintn_t dev_flags;
			net_device*membership_dev;
			allocated->dev=dev;
			allocated->group=group;
			dev=NULL;
			membership_dev=allocated->dev;
			spinlock_lock(&endpoint->lock);
			dev_flags=spinlock_lock_irqsave(&membership_dev->lock);
			if(endpoint->closed)r=EBADF;
			else if(!allocated->dev->registered)r=ENODEV;
			else{
				allocated->next=endpoint->memberships;
				endpoint->memberships=allocated;
					endpoint->multicast_memberships++;
				allocated=NULL;
			}
			spinlock_unlock_irqrestore(&membership_dev->lock,dev_flags);
			spinlock_unlock(&endpoint->lock);
			if(r)(void)netdev_change_rx_mode(
				membership_dev,NETDEV_F_ALLMULTI,-1
			);
		}
	}else if(!r&&membership){
		int changed=netdev_change_rx_mode(
			membership->dev,NETDEV_F_ALLMULTI,-1
		);
		if(changed&&changed!=ENODEV){
			spinlock_lock(&endpoint->lock);
			if(!endpoint->closed){
				membership->next=endpoint->memberships;
				endpoint->memberships=membership;
					endpoint->multicast_memberships++;
				membership=NULL;
			}
			spinlock_unlock(&endpoint->lock);
			r=changed;
		}
	}
	mutex_unlock(&endpoint->state_lock);
	done:
	if(dev)netdev_put(dev);
	if(allocated){
		if(allocated->dev)netdev_put(allocated->dev);
		free(allocated);
	}
	if(membership){
		netdev_put(membership->dev);
		free(membership);
	}
	if(r)return SETERR(r);
	return 0;
}

static int udp_multicast_interface_parse(
	udp_endpoint*endpoint,int level,const socket_buffer*value,uint32_t*out
){
	net_device*dev=NULL;
	int number;
	if(unlikely(!endpoint||!value||!out))RET(EINVAL);
	*out=0;
	if(level==SOL_IPV6){
		CHKRET(udp_option_read_int(value,&number));
		if(unlikely(number<0))RET(EINVAL);
		*out=(uint32_t)number;
	}else if(level==SOL_IP){
		if(value->length>=sizeof(struct ip_mreqn)){
			struct ip_mreqn request;
			if(socket_buffer_read(value,0,&request,sizeof(request))!=0)
				RET(EFAULT);
			if(unlikely(request.imr_ifindex<0))RET(EINVAL);
			*out=(uint32_t)request.imr_ifindex;
			if(!*out&&request.imr_address.s_addr){
				dev=udp_multicast_device_by_ipv4(request.imr_address.s_addr);
				if(!dev)return errno?:EADDRNOTAVAIL;
				*out=dev->ifindex;
				netdev_put(dev);
			}
		}else if(value->length>=sizeof(struct in_addr)){
			struct in_addr address;
			if(socket_buffer_read(value,0,&address,sizeof(address))!=0)
				RET(EFAULT);
			if(address.s_addr){
				dev=udp_multicast_device_by_ipv4(address.s_addr);
				if(!dev)return errno?:EADDRNOTAVAIL;
				*out=dev->ifindex;
				netdev_put(dev);
			}
		}else RET(EINVAL);
	}else RET(ENOPROTOOPT);
	if(*out){
		dev=netdev_get_by_index(*out);
		if(!dev)return errno?:ENODEV;
		if((number=udp_multicast_device_validate(
			dev,&(inet_address){.family=(sa_family_t)endpoint->owner->domain}
		))!=0){
			netdev_put(dev);
			return SETERR(number);
		}
		netdev_put(dev);
	}
	return 0;
}

int udp_multicast_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t ifindex;
	int number,r;
	if(unlikely(!endpoint||!value))RET(EINVAL);
	if(option==IP_ADD_MEMBERSHIP||option==IPV6_ADD_MEMBERSHIP)
		return udp_multicast_membership(sock,value,true);
	if(option==IP_DROP_MEMBERSHIP||option==IPV6_DROP_MEMBERSHIP)
		return udp_multicast_membership(sock,value,false);
	if(option==IP_MULTICAST_IF||option==IPV6_MULTICAST_IF){
		CHKRET(udp_multicast_interface_parse(endpoint,level,value,&ifindex));
		spinlock_lock(&endpoint->lock);
		if(level==SOL_IP)endpoint->multicast_ifindex_v4=ifindex;
		else endpoint->multicast_ifindex_v6=ifindex;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(option==IP_MULTICAST_TTL||option==IPV6_MULTICAST_HOPS){
		if(level==SOL_IP)r=udp_option_read_hop_limit(value,&number);
		else r=udp_option_read_int(value,&number);
		if(r)return r;
		if(number==-1)number=1;
		else if(number<0||number>255)RET(EINVAL);
		spinlock_lock(&endpoint->lock);
		endpoint->multicast_hop_limit=(uint8_t)number;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	if(option==IP_MULTICAST_LOOP||option==IPV6_MULTICAST_LOOP){
		CHKRET(udp_option_read_hop_limit(value,&number));
		spinlock_lock(&endpoint->lock);
		endpoint->multicast_loop=number!=0;
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	RET(ENOPROTOOPT);
}

int udp_multicast_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	udp_endpoint*endpoint=sock?sock->private:NULL;
	uint32_t ifindex;
	int number;
	if(unlikely(!endpoint||!value||!length))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	ifindex=level==SOL_IP?
		endpoint->multicast_ifindex_v4:endpoint->multicast_ifindex_v6;
	number=option==IP_MULTICAST_LOOP||option==IPV6_MULTICAST_LOOP?
		(endpoint->multicast_loop?1:0):endpoint->multicast_hop_limit;
	spinlock_unlock(&endpoint->lock);
	if(option==IP_MULTICAST_IF){
		struct in_addr address={0};
		if(ifindex){
			net_device*dev=netdev_get_by_index(ifindex);
			ipv4_address_info info;
			if(dev&&ipv4_address_get(dev,&info)==0)
				address.s_addr=info.address;
			if(dev)netdev_put(dev);
		}
		return udp_multicast_option_write(
			value,length,&address,sizeof(address)
		);
	}
	if(option==IPV6_MULTICAST_IF)
		return udp_option_write_int(value,length,(int)ifindex);
	if(option==IP_MULTICAST_TTL||option==IP_MULTICAST_LOOP){
		uint8_t byte=(uint8_t)number;
		return udp_multicast_option_write(value,length,&byte,sizeof(byte));
	}
	if(option==IPV6_MULTICAST_HOPS||option==IPV6_MULTICAST_LOOP)
		return udp_option_write_int(value,length,number);
	RET(ENOPROTOOPT);
}

static void udp_multicast_netdev_unregister(net_device*dev){
	udp_membership*detached=NULL,*membership;
	udp_endpoint*endpoint;
	if(unlikely(!dev))return;
	spinlock_lock(&udp_table_lock);
	for(endpoint=udp_registry;endpoint;endpoint=endpoint->registry_next){
		udp_membership**at;
		spinlock_lock(&endpoint->lock);
		for(at=&endpoint->memberships;*at;){
			membership=*at;
			if(membership->dev!=dev){
				at=&membership->next;
				continue;
			}
			*at=membership->next;
			membership->next=detached;
			detached=membership;
		}
		if(endpoint->multicast_ifindex_v4==dev->ifindex)
			endpoint->multicast_ifindex_v4=0;
		if(endpoint->multicast_ifindex_v6==dev->ifindex)
			endpoint->multicast_ifindex_v6=0;
		spinlock_unlock(&endpoint->lock);
	}
	spinlock_unlock(&udp_table_lock);
	while((membership=detached)){
		detached=membership->next;
		netdev_put(membership->dev);
		free(membership);
	}
}

static netdev_unregister_notifier udp_multicast_notifier={
	.notify=udp_multicast_netdev_unregister,
};

int udp_multicast_notifier_register(void){
	return netdev_register_unregister_notifier(&udp_multicast_notifier);
}

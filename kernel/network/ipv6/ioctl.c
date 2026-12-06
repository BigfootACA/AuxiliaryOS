/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv6 address and route ioctls.
 */

#define TAG "ipv6-ioctl"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<net/route.h>
#include<linux/ipv6.h>
#include<linux/ipv6_route.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/ns/capable.h>
#include "ipv6-private.h"

static int ipv6_copy_in(struct mm_struct*mm,void*dst,uint64_t src,size_t length){
	if(!dst||(!src&&length))RET(EFAULT);
	if(mm)return mm_copy_from_user(mm,dst,(uintn_t)src,length)==0?0:EFAULT;
	if(length)memcpy(dst,(const void*)(uintptr_t)src,length);
	return 0;
}

static int ipv6_address_ioctl(struct mm_struct*mm,uint64_t value,bool remove){
	struct in6_ifreq request;
	net_device*dev;
	int r;
	/* usersns: namespace-local; this is the network namespace check. */
	if(mm&&!ns_capable(NULL,NS_CAP_NET_ADMIN))RET(EPERM);
	if(!value||ipv6_copy_in(mm,&request,value,sizeof(request))!=0)RET(EFAULT);
	if(request.ifr6_prefixlen>128||request.ifr6_ifindex<=0)RET(EINVAL);
	if(!(dev=netdev_get_by_index((uint32_t)request.ifr6_ifindex)))return errno?:ENODEV;
	if(remove)r=ipv6_address_delete(dev,&request.ifr6_addr);
	else r=ipv6_address_add(dev,&request.ifr6_addr,(uint8_t)request.ifr6_prefixlen,IPV6_ADDRESS_F_PERMANENT);
	netdev_put(dev);
	return r;
}

static int ipv6_route_ioctl(struct mm_struct*mm,uint64_t value,bool remove){
	struct in6_rtmsg request;
	ipv6_route_info route;
	/* usersns: namespace-local; this is the network namespace check. */
	if(mm&&!ns_capable(NULL,NS_CAP_NET_ADMIN))RET(EPERM);
	if(!value||ipv6_copy_in(mm,&request,value,sizeof(request))!=0)RET(EFAULT);
	if(request.rtmsg_dst_len>128||request.rtmsg_src_len>128||request.rtmsg_ifindex<0)RET(EINVAL);
	if(request.rtmsg_src_len)RET(EOPNOTSUPP);
	memzero(&route,sizeof(route));
	route.destination=request.rtmsg_dst;
	route.gateway=request.rtmsg_gateway;
	route.source=request.rtmsg_src;
	route.prefix_length=(uint8_t)request.rtmsg_dst_len;
	route.metric=request.rtmsg_metric;
	route.flags=request.rtmsg_flags?:RTF_UP;
	route.ifindex=(uint32_t)request.rtmsg_ifindex;
	if(remove)
		return ipv6_route_delete(&route);
	return ipv6_route_add(&route);
}

int ipv6_ioctl(struct socket*sock,uint64_t action,uint64_t value,struct mm_struct*mm,intn_t*result){
	if(result)*result=0;
	if(action==SIOCSIFADDR)return ipv6_address_ioctl(mm,value,false);
	if(action==SIOCDIFADDR)return ipv6_address_ioctl(mm,value,true);
	if(action==SIOCADDRT)return ipv6_route_ioctl(mm,value,false);
	if(action==SIOCDELRT)return ipv6_route_ioctl(mm,value,true);
	return netdev_ioctl(sock,action,value,mm,result);
}

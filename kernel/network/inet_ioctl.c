/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible network administration ioctls.
 */

#define TAG "inet-ioctl"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<net/if.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<kernel/ethernet.h>
#include<kernel/ipv4.h>
#include<kernel/netdevice.h>
#include<kernel/filesystem.h>
#include<kernel/vma.h>

static int copy_in(mm_struct*mm,void*dst,uint64_t src,size_t length){
	if(!dst||(!src&&length))RET(EFAULT);
	if(mm)return mm_copy_from_user(mm,dst,(uintn_t)src,length)==0?0:EFAULT;
	if(length)memcpy(dst,(const void*)(uintptr_t)src,length);
	return 0;
}

static int copy_out(mm_struct*mm,uint64_t dst,const void*src,size_t length){
	if(!src||(!dst&&length))RET(EFAULT);
	if(mm)return mm_copy_to_user(mm,(uintn_t)dst,src,length)==0?0:EFAULT;
	if(length)memcpy((void*)(uintptr_t)dst,src,length);
	return 0;
}

static int copy_name(mm_struct*mm,char out[IFNAMSIZ],uint64_t src){
	memzero(out,IFNAMSIZ);
	if(!src)RET(EFAULT);
	if(mm){
		if(mm_copy_str_from_user(mm,out,(uintn_t)src,IFNAMSIZ)!=0)RET(EFAULT);
	}else{
		for(size_t i=0;i<IFNAMSIZ-1;i++){
			out[i]=((const char*)(uintptr_t)src)[i];
			if(!out[i])break;
		}
	}
	out[IFNAMSIZ-1]=0;
	if(!out[0])RET(ENODEV);
	return 0;
}

static int ifreq_read(mm_struct*mm,uint64_t value,struct ifreq*out){
	if(!value||copy_in(mm,out,value,sizeof(*out))!=0)RET(EFAULT);
	out->ifr_name[IFNAMSIZ-1]=0;
	return 0;
}

static int ifreq_write(mm_struct*mm,uint64_t value,const struct ifreq*in){
	return copy_out(mm,value,in,sizeof(*in));
}

static net_device*ifreq_device(const struct ifreq*request){
	if(!request||!request->ifr_name[0]){
		SETERR(ENODEV);
		return NULL;
	}
	return netdev_get_by_name(request->ifr_name);
}

static void sockaddr_set_inet(struct sockaddr*address,uint32_t value){
	struct sockaddr_in in={.sin_family=AF_INET,.sin_addr={.s_addr=value}};
	memzero(address,sizeof(*address));
	memcpy(address,&in,sizeof(in));
}

static int sockaddr_get_inet(const struct sockaddr*address,uint32_t*out){
	struct sockaddr_in in;
	if(!address||!out)RET(EINVAL);
	memcpy(&in,address,sizeof(in));
	if(in.sin_family!=AF_INET)RET(EAFNOSUPPORT);
	*out=in.sin_addr.s_addr;
	return 0;
}

static int ifconf_ioctl(mm_struct*mm,uint64_t value){
	struct ifconf config;
	net_device_info*devices=NULL;
	struct ifreq*requests=NULL;
	size_t written,total,capacity,bytes;
	int r;
	if(!value||copy_in(mm,&config,value,sizeof(config))!=0)RET(EFAULT);
	if(config.ifc_len<0)RET(EINVAL);
	/* Linux uses a zero-length first call to query the required buffer size. */
	if(config.ifc_len==0&&!config.ifc_buf){
		CHKRET(netdev_snapshot(NULL,0,NULL,&total));
		config.ifc_len=(int)(total*sizeof(struct ifreq));
		return copy_out(mm,value,&config,sizeof(config));
	}
	if(config.ifc_len&&!config.ifc_buf)RET(EFAULT);
	capacity=(size_t)config.ifc_len/sizeof(struct ifreq);
	if(capacity>NETDEV_RX_HANDLERS_MAX*8)capacity=NETDEV_RX_HANDLERS_MAX*8;
	if(capacity&&unlikely(!(devices=calloc(capacity,sizeof(*devices)))))RET(ENOMEM);
	r=netdev_snapshot(devices,capacity,&written,&total);
	if(r!=0)goto out;
	if(written&&unlikely(!(requests=calloc(written,sizeof(*requests))))){r=ENOMEM;goto out;}
	for(size_t i=0;i<written;i++){
		strlcpy(requests[i].ifr_name,devices[i].name,IFNAMSIZ);
		if(devices[i].type==ARPHRD_ETHER||devices[i].type==ARPHRD_LOOPBACK){
			ipv4_address_info address;
			net_device*dev=netdev_get_by_index(devices[i].ifindex);
			if(dev&&ipv4_address_get(dev,&address)==0)
				sockaddr_set_inet(&requests[i].ifr_addr,address.address);
			if(dev)netdev_put(dev);
		}
	}
	bytes=written*sizeof(struct ifreq);
	if(config.ifc_buf&&bytes&&copy_out(mm,(uint64_t)(uintptr_t)config.ifc_buf,requests,bytes)!=0){r=EFAULT;goto out;}
	config.ifc_len=(int)bytes;
	if(copy_out(mm,value,&config,sizeof(config))!=0)r=EFAULT;
	out:
	free(requests),free(devices);
	return r;
}

static int route_ioctl(mm_struct*mm,uint64_t value,bool remove){
	struct rtentry request;
	ipv4_route_info route;
	struct sockaddr_in in;
	net_device*dev=NULL;
	char name[IFNAMSIZ];
	int r;
	if(!value||copy_in(mm,&request,value,sizeof(request))!=0)RET(EFAULT);
	memzero(&route,sizeof(route));
	memcpy(&in,&request.rt_dst,sizeof(in));
	if(in.sin_family!=AF_INET)RET(EAFNOSUPPORT);
	route.destination=in.sin_addr.s_addr;
	memcpy(&in,&request.rt_genmask,sizeof(in));
	if(in.sin_family!=AF_INET)RET(EAFNOSUPPORT);
	route.netmask=in.sin_addr.s_addr;
	memcpy(&in,&request.rt_gateway,sizeof(in));
	if(in.sin_family!=AF_INET)RET(EAFNOSUPPORT);
	route.gateway=in.sin_addr.s_addr;
	route.flags=request.rt_flags;
	if(!route.flags)route.flags=RTF_UP;
	/* rt_pad3 is reserved by the Linux rtentry ABI; use it for the
	 * optional source address without changing the structure layout. */
	route.source=(uint32_t)request.rt_pad3;
	route.metric=request.rt_metric<0?0:(uint32_t)request.rt_metric;
	route.mtu=(uint32_t)request.rt_mtu;
	if(request.rt_dev){
		if(copy_name(mm,name,(uint64_t)(uintptr_t)request.rt_dev)!=0)RET(EFAULT);
		strlcpy(route.name,name,sizeof(route.name));
		dev=netdev_get_by_name(name);
		if(!dev)return errno?:ENODEV;
		route.ifindex=dev->ifindex;
		netdev_put(dev);
	}
	r=remove?ipv4_route_delete(&route):ipv4_route_add(&route);
	return r;
}

static int arp_ioctl(mm_struct*mm,uint64_t value,bool remove,bool query){
	struct arpreq request;
	uint32_t address;
	net_device*dev=NULL;
	uint8_t hardware[ETH_ALEN];
	uint16_t flags=0;
	char name[IFNAMSIZ];
	int r;
	if(!value||copy_in(mm,&request,value,sizeof(request))!=0)RET(EFAULT);
	if((r=sockaddr_get_inet(&request.arp_pa,&address))!=0)return r;
	if(request.arp_dev[0])strlcpy(name,request.arp_dev,sizeof(name));
	else if(request.arp_dev[0]==0)RET(ENODEV);
	dev=netdev_get_by_name(name);
	if(!dev)return errno?:ENODEV;
	if(remove)r=ipv4_arp_delete(dev,address);
	else if(query){
		r=ipv4_arp_lookup(dev,address,hardware,&flags);
		if(!r){
			memzero(request.arp_ha.sa_data,sizeof(request.arp_ha.sa_data));
			request.arp_ha.sa_family=ARPHRD_ETHER;
			memcpy(request.arp_ha.sa_data,hardware,ETH_ALEN);
			request.arp_flags=flags;
			if(copy_out(mm,value,&request,sizeof(request))!=0)r=EFAULT;
		}
	}else{
		if(request.arp_ha.sa_family!=ARPHRD_ETHER){r=EAFNOSUPPORT;goto out;}
		memcpy(hardware,request.arp_ha.sa_data,ETH_ALEN);
		r=ipv4_arp_set(dev,address,hardware,(uint16_t)request.arp_flags);
	}
	out:
	netdev_put(dev);
	return r;
}

int ipv4_ioctl(struct socket*sock,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result){
	struct ifreq request;
	net_device*dev=NULL;
	net_device_info info;
	ipv4_address_info address;
	uint32_t value32;
	int r;
	(void)sock;
	if(result)*result=0;
	if(action==SIOCGIFCONF)return ifconf_ioctl(mm,value);
	if(action==SIOCADDRT)return route_ioctl(mm,value,false);
	if(action==SIOCDELRT)return route_ioctl(mm,value,true);
	if(action==SIOCSARP)return arp_ioctl(mm,value,false,false);
	if(action==SIOCDARP)return arp_ioctl(mm,value,true,false);
	if(action==SIOCGARP)return arp_ioctl(mm,value,false,true);
	if(ifreq_read(mm,value,&request)!=0)RET(EFAULT);
	if(action==SIOCGIFNAME){
		dev=netdev_get_by_index((uint32_t)request.ifr_ifindex);
		if(!dev)return errno?:ENODEV;
		netdev_get_info(dev,&info);
		memzero(request.ifr_name,sizeof(request.ifr_name));
		strlcpy(request.ifr_name,info.name,sizeof(request.ifr_name));
		netdev_put(dev);
		return ifreq_write(mm,value,&request);
	}
	if(action==SIOCGIFINDEX){
		dev=ifreq_device(&request);if(!dev)return errno?:ENODEV;
		request.ifr_ifindex=(int)dev->ifindex;
		netdev_put(dev);
		return ifreq_write(mm,value,&request);
	}
	if(action==SIOCGIFCOUNT){
		size_t total=0;
		if(netdev_snapshot(NULL,0,NULL,&total)!=0)RET(EIO);
		request.ifr_ifindex=(int)total;
		return ifreq_write(mm,value,&request);
	}
	dev=ifreq_device(&request);
	if(!dev)return errno?:ENODEV;
	r=netdev_get_info(dev,&info);
	if(r!=0)goto out;
	switch(action){
		case SIOCSIFNAME:
			request.ifr_newname[IFNAMSIZ-1]=0;
			r=netdev_set_name(dev,request.ifr_newname);
			goto out;
		case SIOCGIFFLAGS:
			request.ifr_flags=(short)info.flags;
			break;
		case SIOCSIFFLAGS:
			r=netdev_set_up(dev,has_bit((uint32_t)(unsigned short)request.ifr_flags,IFF_UP));
			if(!r)r=netdev_set_flags(dev,(uint32_t)(unsigned short)request.ifr_flags,
				IFF_PROMISC|IFF_ALLMULTI|IFF_NOARP);
			goto out;
		case SIOCGIFMTU:request.ifr_mtu=(int)info.mtu;break;
		case SIOCSIFMTU:r=netdev_set_mtu(dev,(uint32_t)request.ifr_mtu);goto out;
		case SIOCGIFTXQLEN:request.ifr_qlen=(int)info.tx_queue_len;break;
		case SIOCSIFTXQLEN:r=netdev_set_tx_queue_len(dev,(uint32_t)request.ifr_qlen);goto out;
		case SIOCGIFHWADDR:
			memzero(&request.ifr_hwaddr,sizeof(request.ifr_hwaddr));
			request.ifr_hwaddr.sa_family=info.type;
			memcpy(request.ifr_hwaddr.sa_data,info.dev_addr,MIN(info.addr_len,sizeof(request.ifr_hwaddr.sa_data)));
			break;
		case SIOCSIFHWADDR:
			if(request.ifr_hwaddr.sa_family!=ARPHRD_ETHER)r=EAFNOSUPPORT;
			else r=netdev_set_address(dev,request.ifr_hwaddr.sa_data,ETH_ALEN);
			goto out;
		case SIOCGIFADDR:case SIOCGIFBRDADDR:case SIOCGIFNETMASK:
			r=ipv4_address_get(dev,&address);if(r!=0)goto out;
			value32=action==SIOCGIFADDR?address.address:
				action==SIOCGIFBRDADDR?address.broadcast:address.netmask;
			sockaddr_set_inet(&request.ifr_addr,value32);
			break;
		case SIOCSIFADDR:case SIOCSIFBRDADDR:case SIOCSIFNETMASK:
			r=sockaddr_get_inet(&request.ifr_addr,&value32);if(r!=0)goto out;
			r=ipv4_address_get(dev,&address);
			if(r==EADDRNOTAVAIL){
				if(action!=SIOCSIFADDR)goto out;
				r=ipv4_address_set(dev,value32,0,0);
				goto out;
			}
			if(r!=0)goto out;
			if(action==SIOCSIFADDR)address.address=value32;
			else if(action==SIOCSIFBRDADDR)address.broadcast=value32;
			else address.netmask=value32;
			r=ipv4_address_set(dev,address.address,address.netmask,address.broadcast);
			goto out;
		case SIOCDIFADDR:
			r=sockaddr_get_inet(&request.ifr_addr,&value32);
			if(r==0)r=ipv4_address_delete(dev,value32);
			goto out;
		default:r=ENOTTY;goto out;
	}
	r=ifreq_write(mm,value,&request);
	out:
	netdev_put(dev);
	return r;
}

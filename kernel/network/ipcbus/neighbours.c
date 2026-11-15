/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "net-bus-neighbours"
#include<kernel/net/event.h>
#include<net/if_arp.h>
#include<stdio.h>
#include"network-bus.h"

static int net_bus_set_neighbour(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value=ipcbus_view_get(request,"value");
	ipcbus_view hardware_view=ipcbus_view_get(value,"hardware");
	net_device*dev;
	struct net_bus_link*link;
	const char*text;
	const uint8_t*hardware;
	size_t length=0;
	int64_t family;
	bool permanent=true;
	uint8_t address[16];
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if(!net_bus_arg_int(value,"family",4,6,&family)||
	   !(text=net_bus_arg_string(value,"address",NULL)))
		return -EINVAL;
	if(ipcbus_view_get(value,"permanent").at&&
	   !net_bus_arg_bool(value,"permanent",&permanent))return -EINVAL;
	hardware=ipcbus_view_blob(hardware_view,&length);
	if(!hardware||length!=6)return -EINVAL;
	if(family==4){
		uint32_t v4;
		if(net_bus_parse_ipv4(text,&v4))return -EINVAL;
		memcpy(address,&v4,sizeof(v4));
	}else if(net_bus_parse_ipv6(text,(struct in6_addr*)address))
		return -EINVAL;
	if((r=net_bus_link_find(request,&dev,&link)))return net_bus_status(r);
	if(family==4){
		uint32_t v4;
		memcpy(&v4,address,sizeof(v4));
		r=ipv4_arp_set(dev,v4,hardware,ATF_COM|
			(permanent?ATF_PERM:0));
	}else r=ipv6_neighbor_set(dev,(struct in6_addr*)address,hardware,
		IPV6_NEIGHBOR_F_COMPLETE|
		(permanent?IPV6_NEIGHBOR_F_PERMANENT:0));
	if(!r)net_bus_link_changed(dev,"neighbour");
	net_bus_link_put(link);
	netdev_put(dev);
	if(r)return net_bus_status(r);
	return 0;
}

static int net_bus_delete_neighbour(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	net_device*dev;
	struct net_bus_link*link;
	const char*text=net_bus_arg_string(request,"address",NULL);
	int64_t family;
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if(!text||!net_bus_arg_int(request,"family",4,6,&family))return -EINVAL;
	if((r=net_bus_link_find(request,&dev,&link)))return net_bus_status(r);
	if(family==4){
		uint32_t v4;
		if(net_bus_parse_ipv4(text,&v4))r=EINVAL;
		else r=ipv4_arp_delete(dev,v4);
	}else{
		struct in6_addr v6;
		if(net_bus_parse_ipv6(text,&v6))r=EINVAL;
		else r=ipv6_neighbor_delete(dev,&v6);
	}
	if(!r)net_bus_link_changed(dev,"neighbour");
	net_bus_link_put(link);
	netdev_put(dev);
	return net_bus_status(r);
}

void net_bus_write_neighbours(
	ipcbus_writer*w,const struct net_bus_link*link
){
	ipv4_arp_info*arp=NULL;
	ipv6_neighbor_info*ndp=NULL;
	size_t total=0,count=0;
	char text[64];
	ipcbus_write_array_begin(w);
	if(!ipv4_arp_snapshot(NULL,0,NULL,&total)&&total&&
	   (arp=calloc(total,sizeof(*arp)))&&
	   !ipv4_arp_snapshot(arp,total,&count,NULL)){
		for(size_t i=0;i<count;i++)if(arp[i].ifindex==link->ifindex){
			net_bus_format_ipv4(arp[i].address,text,sizeof(text));
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"family");ipcbus_write_int(w,4);
			ipcbus_write_key(w,"address");ipcbus_write_string(w,text);
			ipcbus_write_key(w,"hardware");
			ipcbus_write_blob(w,arp[i].hardware,6);
			ipcbus_write_key(w,"state");
			ipcbus_write_string(w,(arp[i].flags&ATF_COM)?
				"reachable":"incomplete");
			ipcbus_write_key(w,"permanent");
			ipcbus_write_bool(w,!!(arp[i].flags&ATF_PERM));
			ipcbus_write_map_end(w);
		}
	}
	free(arp);
	total=count=0;
	if(!ipv6_neighbor_snapshot(NULL,0,NULL,&total)&&total&&
	   (ndp=calloc(total,sizeof(*ndp)))&&
	   !ipv6_neighbor_snapshot(ndp,total,&count,NULL)){
		for(size_t i=0;i<count;i++)if(ndp[i].ifindex==link->ifindex){
			net_bus_format_ipv6(&ndp[i].address,text,sizeof(text));
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"family");ipcbus_write_int(w,6);
			ipcbus_write_key(w,"address");ipcbus_write_string(w,text);
			ipcbus_write_key(w,"hardware");
			ipcbus_write_blob(w,ndp[i].hardware,6);
			ipcbus_write_key(w,"state");
			ipcbus_write_string(w,(ndp[i].flags&
				IPV6_NEIGHBOR_F_COMPLETE)?"reachable":"incomplete");
			ipcbus_write_key(w,"permanent");
			ipcbus_write_bool(w,
				!!(ndp[i].flags&IPV6_NEIGHBOR_F_PERMANENT));
			ipcbus_write_map_end(w);
		}
	}
	free(ndp);
	ipcbus_write_array_end(w);
}

int net_bus_neighbours_add(struct net_bus_link*link){
	int r;
	r=ipcbus_kmethod_create_group(link->path,"SetNeighbour",0,IPCBUS_GROUP_NETADMIN,0750,
		net_bus_set_neighbour,link,&link->set_neighbour);
	if(r)return r;
	return ipcbus_kmethod_create_group(link->path,"DeleteNeighbour",0,IPCBUS_GROUP_NETADMIN,0750,
		net_bus_delete_neighbour,link,&link->delete_neighbour);
}

/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "net-bus-links"
#include<kernel/core/log.h>
#include<net/if_arp.h>
#include<stdio.h>
#include"network-bus.h"

static int net_bus_link_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	net_bus_write_link_info(w,priv);
	return 0;
}

static int net_bus_link_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	net_bus_write_link_state(w,priv);
	return 0;
}

static int net_bus_link_addresses_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	net_bus_write_addresses(w,priv);
	return 0;
}

static int net_bus_link_routes_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	net_bus_write_routes(w,priv);
	return 0;
}

static int net_bus_link_neighbours_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	net_bus_write_neighbours(w,priv);
	return 0;
}

static int net_bus_link_ra_dns_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	net_bus_write_ra_dns(w,priv);
	return 0;
}

static int net_bus_reply_empty(ipcbus_kcall*call){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&length)))
		r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return net_bus_status(r);
}

static int net_bus_set_link(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	net_device*dev;
	struct net_bus_link*link;
	int64_t mtu;
	size_t length=0;
	const void*mac;
	bool up;
	bool changed=false;
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if((r=net_bus_link_find(request,&dev,&link)))return net_bus_status(r);
	value=ipcbus_view_get(request,"up");
	if(value.at)changed=true;
	if(value.at&&!ipcbus_view_bool(value,&up)){
		r=-EINVAL;
		goto out;
	}
	value=ipcbus_view_get(request,"mtu");
	if(value.at)changed=true;
	if(value.at&&(!net_bus_arg_int(request,"mtu",68,65535,&mtu)||
		(r=netdev_set_mtu(dev,mtu))))goto out;
	value=ipcbus_view_get(request,"mac");
	if(value.at)changed=true;
	if(value.at){
		mac=ipcbus_view_blob(value,&length);
		if(!mac||length!=dev->addr_len){
			r=-EINVAL;
			goto out;
		}
		if((r=netdev_set_address(dev,mac,length)))goto out;
	}
	value=ipcbus_view_get(request,"up");
	if(value.at&&(r=netdev_set_up(dev,up)))goto out;
	if(!changed){
		r=-EINVAL;
		goto out;
	}
	net_bus_link_changed(dev,"link");
	r=net_bus_reply_empty(call);
out:
	net_bus_link_put(link);
	netdev_put(dev);
	return net_bus_status(r);
}

static int net_bus_set_ipv6(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	net_device*dev;
	struct net_bus_link*link;
	int64_t metric,priority=0;
	bool accept_ra,autoconf,accept_ra_default;
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if(!net_bus_arg_bool(request,"accept_ra",&accept_ra)||
	   !net_bus_arg_bool(request,"autoconf",&autoconf)||
	   !net_bus_arg_bool(request,"accept_ra_default",&accept_ra_default)||
	   !net_bus_arg_int(request,"default_metric",0,32766,&metric)||
	   (ipcbus_view_get(request,"default_priority").at&&
	    !net_bus_arg_int(request,"default_priority",0,32766,&priority)))
		return -EINVAL;
	if((r=net_bus_link_find(request,&dev,&link)))return net_bus_status(r);
	if((r=ipv6_interface_policy_set(dev,accept_ra,autoconf,
		accept_ra_default,(uint32_t)metric,(unsigned)priority)))goto out;
	net_bus_link_changed(dev,"link");
out:
	net_bus_link_put(link);
	netdev_put(dev);
	if(r)return net_bus_status(r);
	return net_bus_reply_empty(call);
}

static int net_bus_release(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	net_device*dev;
	struct net_bus_link*link;
	const char*owner=net_bus_arg_string(request,"owner",NULL);
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if((r=net_bus_owner_check(call,owner)))return r;
	if((r=net_bus_link_find(request,&dev,&link)))return net_bus_status(r);
	net_bus_resources_remove(link,owner);
	net_bus_link_changed(dev,"link");
	net_bus_link_put(link);
	netdev_put(dev);
	return net_bus_reply_empty(call);
}

int net_bus_link_objects_add(struct net_bus_link*link){
	int r;
	if(!link||!link->dev)return EINVAL;
	if((r=ipcbus_kproperty_create_lazy(link->path,"Info",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_link_info_read,link,
		&link->info)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(link->path,"State",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_link_state_read,link,
		&link->state)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(link->path,"Addresses",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_link_addresses_read,link,
		&link->addresses)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(link->path,"Routes",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_link_routes_read,link,
		&link->routes)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(link->path,"Neighbours",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_link_neighbours_read,link,
		&link->neighbours)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(link->path,"RaDns",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_link_ra_dns_read,link,
		&link->ra_dns)))goto fail;
	r=ipcbus_kmethod_create_group(link->path,"SetLink",0,IPCBUS_GROUP_NETADMIN,IPCBUS_SYSTEM_ONLY|0750,net_bus_set_link,link,&link->set_link);
	if(r)goto fail;
	r=ipcbus_kmethod_create_group(link->path,"SetIpv6",0,IPCBUS_GROUP_NETADMIN,IPCBUS_SYSTEM_ONLY|0750,net_bus_set_ipv6,link,&link->set_ipv6);
	if(r)goto fail;
	r=ipcbus_kmethod_create_group(link->path,"Release",0,IPCBUS_GROUP_NETADMIN,IPCBUS_SYSTEM_ONLY|0750,net_bus_release,link,&link->release);
	if(r)goto fail;
	if((r=net_bus_addresses_add(link)))goto fail;
	if((r=net_bus_routes_add(link)))goto fail;
	if((r=net_bus_neighbours_add(link)))goto fail;
	return 0;
fail:
	net_bus_link_objects_remove(link);
	return r;
}

int net_bus_link_create(net_device*dev,struct net_bus_link**out){
	struct net_bus_link*link;
	unsigned count=0;
	int r;
	if(out)*out=NULL;
	if(!dev)return EINVAL;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(link=net_bus_links;link;link=link->next)if(link->dev==dev){
		mutex_unlock(&net_bus_lock);
		return EEXIST;
	}else count++;
	mutex_unlock(&net_bus_lock);
	if(count>=NET_BUS_LINKS_MAX)return ENOSPC;
	if(!(link=zalloc(sizeof(*link))))return ENOMEM;
	link->dev=netdev_get(dev);
	link->ifindex=dev->ifindex;
	link->incarnation=dev->incarnation;
	link->accept_ra=true;
	link->autoconf=true;
	link->accept_ra_default=true;
	link->default_metric=1024;
	link->refs=1;
	snprintf(link->id,sizeof(link->id),"l%u_%u",
		link->ifindex,link->incarnation);
	snprintf(link->path,sizeof(link->path),NET_BUS_PATH"/Links/%s",
		link->id);
	if((r=net_bus_link_objects_add(link))){
		netdev_put(link->dev);
		free(link);
		return r;
	}
	mutex_lock_uninterruptible(&net_bus_lock);
	link->next=net_bus_links;
	net_bus_links=link;
	mutex_unlock(&net_bus_lock);
	if(out)*out=link;
	return 0;
}

int netdev_ipcbus_path(const net_device*dev,char*path,size_t size){
	struct net_bus_link*link;
	int r;
	if(!dev||!path||!size)return EINVAL;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(link=net_bus_links;link;link=link->next)if(link->dev==dev&&
	   !link->removed){
		r=strlcpy(path,link->path,size)>=size?ENAMETOOLONG:0;
		mutex_unlock(&net_bus_lock);
		return r;
	}
	mutex_unlock(&net_bus_lock);
	if((r=net_bus_link_create((net_device*)dev,NULL))&&r!=EEXIST)return r;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(link=net_bus_links;link;link=link->next)if(link->dev==dev&&
	   !link->removed){
		r=strlcpy(path,link->path,size)>=size?ENAMETOOLONG:0;
		mutex_unlock(&net_bus_lock);
		return r;
	}
	mutex_unlock(&net_bus_lock);
	return ENOENT;
}

void net_bus_link_objects_remove(struct net_bus_link*link){
	bool found=false;
	if(!link)return;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(struct net_bus_link**at=&net_bus_links;*at;at=&(*at)->next)
		if(*at==link){
			*at=link->next;
			link->removed=true;
			found=true;
			break;
		}
	mutex_unlock(&net_bus_lock);
	net_bus_resources_remove_link(link);
	ipcbus_kmethod_destroy(link->set_link);
	ipcbus_kmethod_destroy(link->set_ipv6);
	ipcbus_kmethod_destroy(link->apply);
	ipcbus_kmethod_destroy(link->set_neighbour);
	ipcbus_kmethod_destroy(link->delete_neighbour);
	ipcbus_kmethod_destroy(link->release);
	ipcbus_kproperty_destroy(link->info);
	ipcbus_kproperty_destroy(link->state);
	ipcbus_kproperty_destroy(link->addresses);
	ipcbus_kproperty_destroy(link->routes);
	ipcbus_kproperty_destroy(link->neighbours);
	ipcbus_kproperty_destroy(link->ra_dns);
	link->set_link=NULL;
	link->set_ipv6=NULL;
	link->apply=NULL;
	link->set_neighbour=NULL;
	link->delete_neighbour=NULL;
	link->release=NULL;
	link->info=link->state=link->addresses=NULL;
	link->routes=link->neighbours=link->ra_dns=NULL;
	if(found)net_bus_link_put(link);
}

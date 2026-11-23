/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "net-bus-routes"
#include<defines.h>
#include<kernel/core/log.h>
#include<kernel/net/event.h>
#include<kernel/task/workqueue.h>
#include<net/route.h>
#include<stdio.h>
#include"network-bus.h"

#define NET_BUS_ROUTE_MAX 128U

struct net_bus_route{
	struct net_bus_route*next;
	char owner[41];
	net_device*dev;
	uint32_t ifindex;
	uint32_t incarnation;
	uint8_t family;
	uint32_t v4_destination;
	uint32_t v4_gateway;
	uint32_t v4_source;
	uint32_t v4_mask;
	struct in6_addr v6_destination;
	struct in6_addr v6_gateway;
	struct in6_addr v6_source;
	unsigned prefix;
	unsigned metric;
	uint64_t valid;
	bool applied;
};

static struct net_bus_route*net_bus_route_list;

static unsigned net_bus_prefix4(uint32_t mask){
	unsigned prefix=0;
	mask=ntohl(mask);
	while(mask&0x80000000U){
		prefix++;
		mask<<=1;
	}
	return prefix;
}

static void net_bus_route_info_v4(
	const struct net_bus_route*route,ipv4_route_info*info
){
	*info=(ipv4_route_info){
		.ifindex=route->ifindex,
		.destination=route->v4_destination,
		.gateway=route->v4_gateway,
		.netmask=route->v4_mask,
		.source=route->v4_source,
		.metric=route->metric,
		.flags=RTF_UP|(route->v4_gateway?RTF_GATEWAY:0),
	};
}

static void net_bus_route_info_v6(
	const struct net_bus_route*route,ipv6_route_info*info
){
	*info=(ipv6_route_info){
		.ifindex=route->ifindex,
		.destination=route->v6_destination,
		.gateway=route->v6_gateway,
		.source=route->v6_source,
		.prefix_length=(uint8_t)route->prefix,
		.metric=route->metric,
		.flags=RTF_UP|(ipv6_address_unspecified(&route->v6_gateway)?
			0:RTF_GATEWAY),
	};
}

static bool net_bus_route_borrow_v4(const struct net_bus_route*route){
	ipv4_route_info*all;
	size_t total=0,count=0;
	bool found=false;
	if(ipv4_route_snapshot(NULL,0,NULL,&total)||!total)return false;
	all=calloc(total,sizeof(*all));
	if(!all)return false;
	if(!ipv4_route_snapshot(all,total,&count,NULL))
		for(size_t i=0;i<count;i++)
			if(all[i].ifindex==route->ifindex&&
			   all[i].destination==route->v4_destination&&
			   all[i].netmask==route->v4_mask&&
			   all[i].gateway==route->v4_gateway&&
			   all[i].metric==route->metric){
				found=true;
				break;
			}
	free(all);
	return found;
}

static bool net_bus_route_borrow_v6(const struct net_bus_route*route){
	ipv6_route_info*all;
	size_t total=0,count=0;
	bool found=false;
	if(ipv6_route_snapshot(NULL,0,NULL,&total)||!total)return false;
	all=calloc(total,sizeof(*all));
	if(!all)return false;
	if(!ipv6_route_snapshot(all,total,&count,NULL))
		for(size_t i=0;i<count;i++)
			if(all[i].ifindex==route->ifindex&&
			   all[i].prefix_length==(uint8_t)route->prefix&&
			   ipv6_address_equal(&all[i].destination,&route->v6_destination)&&
			   ipv6_address_equal(&all[i].gateway,&route->v6_gateway)&&
			   all[i].metric==route->metric){
				found=true;
				break;
			}
	free(all);
	return found;
}

static int net_bus_route_kernel_add(struct net_bus_route*route){
	int r;
	if(route->family==4){
		ipv4_route_info info;
		net_bus_route_info_v4(route,&info);
		r=ipv4_route_add_owned(&info,net_bus_owner_token(route->owner));
		if(r==EEXIST&&net_bus_route_borrow_v4(route))return 0;
	}else{
		ipv6_route_info info;
		net_bus_route_info_v6(route,&info);
		r=ipv6_route_add_owned(&info,net_bus_owner_token(route->owner),
			route->valid?route->valid:UINT64_MAX);
		if(r==EEXIST&&net_bus_route_borrow_v6(route))return 0;
	}
	if(!r)route->applied=true;
	return r;
}

static void net_bus_route_kernel_del(struct net_bus_route*route){
	int r;
	if(!route->applied)return;
	if(route->family==4){
		ipv4_route_info info;
		net_bus_route_info_v4(route,&info);
		r=ipv4_route_delete_owned(&info,
			net_bus_owner_token(route->owner));
	}else{
		ipv6_route_info info;
		net_bus_route_info_v6(route,&info);
		r=ipv6_route_delete_owned(&info,
			net_bus_owner_token(route->owner));
	}
	if(r&&r!=ESRCH&&r!=ENOENT)
		log_warn("remove owned route failed: %s",strerror(r));
	route->applied=false;
}

void net_bus_routes_destroy(struct net_bus_route*list){
	while(list){
		struct net_bus_route*route=list;
		list=list->next;
		netdev_put(route->dev);
		free(route);
	}
}

void net_bus_routes_kernel_remove(struct net_bus_route*list){
	for(;list;list=list->next)net_bus_route_kernel_del(list);
}

int net_bus_routes_kernel_add(struct net_bus_route*list){
	struct net_bus_route*route;
	int r=0;
	for(route=list;route;route=route->next)
		if((r=net_bus_route_kernel_add(route)))break;
	if(r)net_bus_routes_kernel_remove(list);
	return r;
}

int net_bus_routes_kernel_restore(struct net_bus_route*list){
	int r=0;
	for(;list;list=list->next)
		if(!list->applied&&(r=net_bus_route_kernel_add(list)))break;
	if(r)net_bus_routes_kernel_remove(list);
	return r;
}

struct net_bus_route*net_bus_routes_detach_owner(
	struct net_bus_link*link,const char*owner
){
	struct net_bus_route*removed=NULL;
	for(struct net_bus_route**at=&net_bus_route_list;*at;){
		struct net_bus_route*route=*at;
		if(route->dev!=link->dev||strcmp(route->owner,owner)){
			at=&route->next;
			continue;
		}
		*at=route->next;
		route->next=removed;
		removed=route;
	}
	return removed;
}

static struct net_bus_route*net_bus_routes_detach_link(
	struct net_bus_link*link
){
	struct net_bus_route*removed=NULL;
	for(struct net_bus_route**at=&net_bus_route_list;*at;){
		struct net_bus_route*route=*at;
		if(route->dev!=link->dev){
			at=&route->next;
			continue;
		}
		*at=route->next;
		route->next=removed;
		removed=route;
	}
	return removed;
}

void net_bus_routes_attach(struct net_bus_route*list){
	while(list){
		struct net_bus_route*route=list;
		list=list->next;
		route->next=net_bus_route_list;
		net_bus_route_list=route;
	}
}

static int net_bus_parse_route_spec(ipcbus_view spec,
	struct net_bus_route*out){
	int64_t family,metric=0,valid=0;
	unsigned prefix=0;
	const char*destination;
	const char*gateway;
	const char*source;
	if(!net_bus_arg_int(spec,"family",4,6,&family)||
	   !net_bus_arg_int(spec,"metric",0,32766,&metric))
		return EINVAL;
	if(!(destination=net_bus_arg_string(spec,"destination",NULL)))
		return EINVAL;
	gateway=net_bus_arg_string(spec,"gateway",NULL);
	source=net_bus_arg_string(spec,"source",NULL);
	out->family=(uint8_t)family;
	out->metric=(unsigned)metric;
	if(family==4){
		if(net_bus_parse_cidr4(destination,&out->v4_destination,
			&prefix))return EINVAL;
		out->v4_mask=prefix?htonl(UINT32_MAX<<(32-prefix)):0;
		out->v4_destination=htonl(
			ntohl(out->v4_destination)&ntohl(out->v4_mask));
		if(gateway&&net_bus_parse_ipv4(gateway,&out->v4_gateway))
			return EINVAL;
		if(source&&net_bus_parse_ipv4(source,&out->v4_source))
			return EINVAL;
	}else{
		if(net_bus_parse_cidr6(destination,&out->v6_destination,
			&prefix))return EINVAL;
		if(gateway&&net_bus_parse_ipv6(gateway,&out->v6_gateway))
			return EINVAL;
		if(source&&net_bus_parse_ipv6(source,&out->v6_source))
			return EINVAL;
	}
	out->prefix=(unsigned)prefix;
	if(ipcbus_view_get(spec,"valid_until_ms").at&&
	   !net_bus_arg_int(spec,"valid_until_ms",0,INT64_MAX,&valid))
		return EINVAL;
	out->valid=(uint64_t)valid;
	return 0;
}

int net_bus_routes_prepare(
	struct net_bus_link*link,ipcbus_view request,const char*owner,
	struct net_bus_route**out
){
	ipcbus_view routes=ipcbus_view_get(request,"routes");
	struct net_bus_route*list=NULL;
	size_t count;
	int r=0;
	if(out)*out=NULL;
	if(!link||!owner||!owner[0]||!routes.at)return EINVAL;
	if(ipcbus_view_type(routes)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	count=ipcbus_view_count(routes);
	if(count>NET_BUS_ROUTE_MAX)return ENOSPC;
	for(size_t i=0;i<count;i++){
		struct net_bus_route*route=zalloc(sizeof(*route));
		if(!route){r=ENOMEM;break;}
		route->dev=netdev_get(link->dev);
		if(!route->dev){free(route);r=ENODEV;break;}
		route->ifindex=link->ifindex;
		route->incarnation=link->incarnation;
		snprintf(route->owner,sizeof(route->owner),"%s",owner);
		if((r=net_bus_parse_route_spec(ipcbus_view_at(routes,i),route))){
			netdev_put(route->dev);
			free(route);
			break;
		}
		route->next=list;
		list=route;
	}
	if(r)net_bus_routes_destroy(list);
	else *out=list;
	return r;
}

static void net_bus_expire_worker(work_struct*work);
static DECLARE_DELAYED_WORK(net_bus_expire_work,net_bus_expire_worker);

#ifdef CONFIG_FULL_SELFTEST
bool net_bus_expiry_pending(void){
	return delayed_work_pending(&net_bus_expire_work);
}
#endif

/* net_bus_config_lock serializes resource changes and timer updates. */
static void net_bus_rearm_expiry(void){
	uint64_t next=net_bus_addresses_deadline(),now;
	for(struct net_bus_route*r=net_bus_route_list;r;r=r->next)
		if(r->valid)next=MIN(next,r->valid);
	if(next==UINT64_MAX){
		(void)cancel_delayed_work(&net_bus_expire_work);
	}else if(net_bus_boot_time_ms(&now)){
		(void)mod_delayed_work(system_wq,&net_bus_expire_work,next>now?next-now:0);
	}
}

static int net_bus_apply(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	struct net_bus_address*addresses=NULL,*old_addresses=NULL;
	struct net_bus_route*routes=NULL,*old_routes=NULL;
	net_device*dev;
	struct net_bus_link*link;
	const char*owner=net_bus_arg_string(request,"owner",NULL);
	int64_t expected;
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if((r=net_bus_owner_check(call,owner)))return r;
	if(!net_bus_arg_int(request,"expected_generation",1,INT64_MAX,&expected))
		return -EINVAL;
	if((r=net_bus_link_find(request,&dev,&link)))return net_bus_status(r);
	if((r=net_bus_addresses_prepare(link,request,owner,&addresses)))goto out;
	if((r=net_bus_routes_prepare(link,request,owner,&routes)))goto out;
	mutex_lock_uninterruptible(&net_bus_config_lock);
	if((uint64_t)expected!=net_bus_generation){
		mutex_unlock(&net_bus_config_lock);
		r=ESTALE;
		goto out;
	}
	old_addresses=net_bus_addresses_detach_owner(link,owner);
	old_routes=net_bus_routes_detach_owner(link,owner);
	net_bus_routes_kernel_remove(old_routes);
	net_bus_addresses_kernel_remove(old_addresses);
	r=net_bus_addresses_kernel_add(addresses);
	if(!r)r=net_bus_routes_kernel_add(routes);
	if(r){
		net_bus_routes_kernel_remove(routes);
		net_bus_addresses_kernel_remove(addresses);
		net_bus_addresses_kernel_restore(old_addresses);
		net_bus_routes_kernel_restore(old_routes);
		net_bus_addresses_attach(old_addresses);
		net_bus_routes_attach(old_routes);
		old_addresses=NULL;
		old_routes=NULL;
	}else{
		net_bus_addresses_attach(addresses);
		net_bus_routes_attach(routes);
		addresses=NULL;
		routes=NULL;
	}
	net_bus_rearm_expiry();
	mutex_unlock(&net_bus_config_lock);
	if(!r){
		net_bus_addresses_destroy(old_addresses);
		net_bus_routes_destroy(old_routes);
		net_bus_link_changed(dev,"link");
	}
out:
	net_bus_addresses_destroy(addresses);
	net_bus_routes_destroy(routes);
	net_bus_link_put(link);
	netdev_put(dev);
	return net_bus_status(r);
}

static const struct net_bus_route*net_bus_route_find_v4(
	net_device*dev,const ipv4_route_info*info
){
	struct net_bus_route*route;
	for(route=net_bus_route_list;route;route=route->next)
		if(route->dev==dev&&route->family==4&&
		   route->v4_destination==info->destination&&
		   route->v4_mask==info->netmask&&
		   route->v4_gateway==info->gateway&&
		   route->metric==info->metric)return route;
	return NULL;
}

static const struct net_bus_route*net_bus_route_find_v6(
	net_device*dev,const ipv6_route_info*info
){
	struct net_bus_route*route;
	for(route=net_bus_route_list;route;route=route->next)
		if(route->dev==dev&&route->family==6&&
		   route->prefix==info->prefix_length&&
		   ipv6_address_equal(&route->v6_destination,&info->destination)&&
		   ipv6_address_equal(&route->v6_gateway,&info->gateway)&&
		   route->metric==info->metric)return route;
	return NULL;
}

void net_bus_write_routes(
	ipcbus_writer*w,const struct net_bus_link*link
){
	ipv4_route_info*v4=NULL;
	ipv6_route_info*v6=NULL;
	size_t total=0,count=0;
	char destination[64],gateway[64],source[64];
	ipcbus_write_array_begin(w);
	if(!ipv4_route_snapshot(NULL,0,NULL,&total)&&total&&
	   (v4=calloc(total,sizeof(*v4)))&&
	   !ipv4_route_snapshot(v4,total,&count,NULL)){
		for(size_t i=0;i<count;i++)if(v4[i].ifindex==link->ifindex){
			struct net_bus_route resource={0};
			struct net_bus_route*found;
			bool owned=false;
			net_bus_format_ipv4(v4[i].destination,destination,
				sizeof(destination));
			if(v4[i].gateway)net_bus_format_ipv4(v4[i].gateway,
				gateway,sizeof(gateway));
			else gateway[0]=0;
			if(v4[i].source)net_bus_format_ipv4(v4[i].source,
				source,sizeof(source));
			else source[0]=0;
			mutex_lock_uninterruptible(&net_bus_config_lock);
			found=(struct net_bus_route*)net_bus_route_find_v4(
				link->dev,&v4[i]);
			if(found){
				resource=*found;
				owned=true;
			}
			mutex_unlock(&net_bus_config_lock);
			net_bus_write_route(w,4,destination,gateway,source,
				net_bus_prefix4(v4[i].netmask),v4[i].metric,
				owned?"static":"kernel",owned?resource.owner:NULL,
				resource.valid);
		}
	}
	free(v4);
	total=count=0;
	if(!ipv6_route_snapshot(NULL,0,NULL,&total)&&total&&
	   (v6=calloc(total,sizeof(*v6)))&&
	   !ipv6_route_snapshot(v6,total,&count,NULL)){
		for(size_t i=0;i<count;i++)if(v6[i].ifindex==link->ifindex){
			struct net_bus_route resource={0};
			struct net_bus_route*found;
			bool owned=false;
			net_bus_format_ipv6(&v6[i].destination,destination,
				sizeof(destination));
			if(!ipv6_address_unspecified(&v6[i].gateway))
				net_bus_format_ipv6(&v6[i].gateway,gateway,
					sizeof(gateway));
			else gateway[0]=0;
			if(!ipv6_address_unspecified(&v6[i].source))
				net_bus_format_ipv6(&v6[i].source,source,
					sizeof(source));
			else source[0]=0;
			mutex_lock_uninterruptible(&net_bus_config_lock);
			found=(struct net_bus_route*)net_bus_route_find_v6(
				link->dev,&v6[i]);
			if(found){
				resource=*found;
				owned=true;
			}
			mutex_unlock(&net_bus_config_lock);
			net_bus_write_route(w,6,destination,gateway,source,
				v6[i].prefix_length,v6[i].metric,
				owned?"static":"kernel",owned?resource.owner:NULL,
				resource.valid);
		}
	}
	free(v6);
	ipcbus_write_array_end(w);
}

int net_bus_route_get(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*text=net_bus_arg_string(request,"address",NULL);
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint32_t v4;
	struct in6_addr v6;
	bool ipv6=false;
	int r;
	(void)priv;
	if(!text)return -EINVAL;
	if(net_bus_parse_ipv4(text,&v4))ipv6=true;
	if(ipv6&&net_bus_parse_ipv6(text,&v6))return -EINVAL;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"route");
	if(ipv6){
		ipv6_route_info*all=NULL;
		size_t total=0,count=0;
		const ipv6_route_info*best=NULL;
		if(!ipv6_route_snapshot(NULL,0,NULL,&total)&&total&&
		   (all=calloc(total,sizeof(*all)))&&
		   !ipv6_route_snapshot(all,total,&count,NULL)){
			for(size_t i=0;i<count;i++)if(
				ipv6_prefix_match(&v6,&all[i].destination,
					all[i].prefix_length)&&
				(!best||all[i].prefix_length>best->prefix_length))
				best=&all[i];
		}
		if(best){
			char destination[64],gateway[64],source[64];
			net_bus_format_ipv6(&best->destination,destination,
				sizeof(destination));
			if(!ipv6_address_unspecified(&best->gateway))
				net_bus_format_ipv6(&best->gateway,gateway,
					sizeof(gateway));
			else gateway[0]=0;
			if(!ipv6_address_unspecified(&best->source))
				net_bus_format_ipv6(&best->source,source,
					sizeof(source));
			else source[0]=0;
			net_bus_write_route(&w,6,destination,gateway,source,
				best->prefix_length,best->metric,"kernel",NULL,0);
		}else ipcbus_write_null(&w);
		free(all);
	}else{
		ipv4_route_info*all=NULL;
		size_t total=0,count=0;
		const ipv4_route_info*best=NULL;
		if(!ipv4_route_snapshot(NULL,0,NULL,&total)&&total&&
		   (all=calloc(total,sizeof(*all)))&&
		   !ipv4_route_snapshot(all,total,&count,NULL)){
			for(size_t i=0;i<count;i++)if(
				(v4&all[i].netmask)==(all[i].destination&all[i].netmask)&&
				(!best||net_bus_prefix4(all[i].netmask)>
					net_bus_prefix4(best->netmask)))best=&all[i];
		}
		if(best){
			char destination[64],gateway[64],source[64];
			net_bus_format_ipv4(best->destination,destination,
				sizeof(destination));
			if(best->gateway)net_bus_format_ipv4(best->gateway,
				gateway,sizeof(gateway));
			else gateway[0]=0;
			if(best->source)net_bus_format_ipv4(best->source,
				source,sizeof(source));
			else source[0]=0;
			net_bus_write_route(&w,4,destination,gateway,source,
				net_bus_prefix4(best->netmask),best->metric,
				"kernel",NULL,0);
		}else ipcbus_write_null(&w);
		free(all);
	}
	ipcbus_write_map_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&length)))
		r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return net_bus_status(r);
}

int net_bus_routes_add(struct net_bus_link*link){
	if(link->apply)return EEXIST;
	return ipcbus_kmethod_create_group(link->path,"Apply",0,IPCBUS_GROUP_NETADMIN,IPCBUS_SYSTEM_ONLY|0750,net_bus_apply,link,&link->apply);
}

static void net_bus_routes_remove_owner(
	struct net_bus_link*link,const char*owner
){
	struct net_bus_route*removed;
	mutex_lock_uninterruptible(&net_bus_config_lock);
	removed=net_bus_routes_detach_owner(link,owner);
	net_bus_routes_kernel_remove(removed);
	net_bus_routes_destroy(removed);
	mutex_unlock(&net_bus_config_lock);
}

static void net_bus_routes_remove_link(struct net_bus_link*link){
	struct net_bus_route*removed;
	mutex_lock_uninterruptible(&net_bus_config_lock);
	removed=net_bus_routes_detach_link(link);
	net_bus_routes_kernel_remove(removed);
	net_bus_routes_destroy(removed);
	mutex_unlock(&net_bus_config_lock);
}

static bool net_bus_routes_expire(uint64_t now){
	struct net_bus_route*removed=NULL;
	for(struct net_bus_route**at=&net_bus_route_list;*at;){
		struct net_bus_route*route=*at;
		if(!route->valid||route->valid>now){
			at=&route->next;
			continue;
		}
		*at=route->next;
		route->next=removed;
		removed=route;
	}
	bool changed=removed!=NULL;
	net_bus_routes_kernel_remove(removed);
	net_bus_routes_destroy(removed);
	return changed;
}

void net_bus_resources_remove(struct net_bus_link*link,const char*owner){
	net_bus_routes_remove_owner(link,owner);
	net_bus_addresses_remove_owner(link,owner);
	mutex_lock_uninterruptible(&net_bus_config_lock);
	net_bus_rearm_expiry();
	mutex_unlock(&net_bus_config_lock);
}

void net_bus_resources_remove_link(struct net_bus_link*link){
	net_bus_routes_remove_link(link);
	net_bus_addresses_remove_link(link);
	mutex_lock_uninterruptible(&net_bus_config_lock);
	net_bus_rearm_expiry();
	mutex_unlock(&net_bus_config_lock);
}

static void net_bus_expire_worker(work_struct*work){
	uint64_t now;
	(void)work;
	if(!net_bus_boot_time_ms(&now))return;
	mutex_lock_uninterruptible(&net_bus_config_lock);
	bool changed=net_bus_routes_expire(now);
	changed|=net_bus_addresses_expire(now);
	net_bus_rearm_expiry();
	mutex_unlock(&net_bus_config_lock);
	if(changed)net_bus_generation_bump();
}

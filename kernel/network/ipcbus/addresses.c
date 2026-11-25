/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "net-bus-addresses"
#include<defines.h>
#include<kernel/core/log.h>
#include<kernel/net/event.h>
#include<stdio.h>
#include"network-bus.h"

#define NET_BUS_ADDRESS_MAX 64U

struct net_bus_address{
	struct net_bus_address*next;
	char owner[41];
	net_device*dev;
	uint32_t ifindex;
	uint32_t incarnation;
	uint8_t family;
	uint32_t v4;
	struct in6_addr v6;
	unsigned prefix;
	uint64_t preferred;
	uint64_t valid;
	bool applied;
};

static struct net_bus_address*net_bus_addresses;

static int net_bus_parse_address_spec(ipcbus_view spec,
	struct net_bus_address*out){
	int64_t family,prefix,preferred=0,valid=0;
	const char*text;
	if(!net_bus_arg_int(spec,"family",4,6,&family)||
	   !net_bus_arg_int(spec,"prefix",0,128,&prefix))
		return EINVAL;
	if(!(text=net_bus_arg_string(spec,"address",NULL))||!text[0])
		return EINVAL;
	if(family==4){
		if(net_bus_parse_ipv4(text,&out->v4)||
		   !ipv4_address_usable(out->v4,(unsigned)prefix))return EINVAL;
	}else if(net_bus_parse_ipv6(text,&out->v6))return EINVAL;
	out->family=(uint8_t)family;
	out->prefix=(unsigned)prefix;
	if(ipcbus_view_get(spec,"preferred_until_ms").at&&
	   !net_bus_arg_int(spec,"preferred_until_ms",0,INT64_MAX,&preferred))
		return EINVAL;
	if(ipcbus_view_get(spec,"valid_until_ms").at&&
	   !net_bus_arg_int(spec,"valid_until_ms",0,INT64_MAX,&valid))
		return EINVAL;
	if(valid&&preferred>valid)return EINVAL;
	if(valid&&!preferred)preferred=valid;
	out->preferred=(uint64_t)preferred;
	out->valid=(uint64_t)valid;
	return 0;
}

void net_bus_addresses_destroy(struct net_bus_address*list){
	while(list){
		struct net_bus_address*address=list;
		list=list->next;
		netdev_put(address->dev);
		free(address);
	}
}

int net_bus_addresses_prepare(
	struct net_bus_link*link,ipcbus_view request,const char*owner,
	struct net_bus_address**out
){
	ipcbus_view addresses=ipcbus_view_get(request,"addresses");
	struct net_bus_address*list=NULL;
	size_t count;
	int r=0;
	if(out)*out=NULL;
	if(!link||!owner||!owner[0]||!addresses.at)return EINVAL;
	if(ipcbus_view_type(addresses)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	count=ipcbus_view_count(addresses);
	if(count>NET_BUS_ADDRESS_MAX)return ENOSPC;
	for(size_t i=0;i<count;i++){
		struct net_bus_address*address=zalloc(sizeof(*address));
		if(!address){r=ENOMEM;break;}
		address->dev=netdev_get(link->dev);
		if(!address->dev){free(address);r=ENODEV;break;}
		address->ifindex=link->ifindex;
		address->incarnation=link->incarnation;
		snprintf(address->owner,sizeof(address->owner),"%s",owner);
		if((r=net_bus_parse_address_spec(ipcbus_view_at(addresses,i),
			address))){
			netdev_put(address->dev);
			free(address);
			break;
		}
		address->next=list;
		list=address;
	}
	if(r)net_bus_addresses_destroy(list);
	else *out=list;
	return r;
}

static int net_bus_address_kernel_add(struct net_bus_address*address){
	ipv4_address_info info4;
	ipv6_address_info info6;
	uint32_t mask,broadcast;
	int r;
	if(address->family==4){
		mask=address->prefix?htonl(UINT32_MAX<<(32-address->prefix)):0;
		broadcast=htonl(ntohl(address->v4)|~ntohl(mask));
		if(!ipv4_address_get_exact(address->dev,address->v4,&info4)){
			if(info4.netmask!=mask||info4.broadcast!=broadcast)
				return EEXIST;
			return 0;
		}
		r=ipv4_address_claim(address->dev,address->v4,mask,broadcast,
			net_bus_owner_token(address->owner));
	}else{
		if(!ipv6_address_get_exact(address->dev,&address->v6,&info6)){
			if(info6.prefix_length!=(uint8_t)address->prefix)
				return EEXIST;
			return 0;
		}
		r=ipv6_address_add_owned(address->dev,&address->v6,
			(uint8_t)address->prefix,IPV6_ADDRESS_F_PERMANENT,
			net_bus_owner_token(address->owner),
			address->preferred?address->preferred:UINT64_MAX,
			address->valid?address->valid:UINT64_MAX);
	}
	if(!r)address->applied=true;
	return r;
}

static void net_bus_address_kernel_del(struct net_bus_address*address){
	int r;
	if(!address->applied)return;
	if(address->family==4)r=ipv4_address_delete_owned(address->dev,
		address->v4,net_bus_owner_token(address->owner));
	else r=ipv6_address_delete_owned(address->dev,&address->v6,
		net_bus_owner_token(address->owner));
	if(r&&r!=EADDRNOTAVAIL&&r!=ESRCH)
		log_warn("remove owned address %s failed: %s",
			address->family==4?"IPv4":"IPv6",strerror(r));
	address->applied=false;
}

void net_bus_addresses_kernel_remove(struct net_bus_address*list){
	for(;list;list=list->next)net_bus_address_kernel_del(list);
}

int net_bus_addresses_kernel_restore(struct net_bus_address*list){
	int r=0;
	for(;list;list=list->next)if(!list->applied&&(r=net_bus_address_kernel_add(list)))
		break;
	if(r)net_bus_addresses_kernel_remove(list);
	return r;
}

int net_bus_addresses_kernel_add(struct net_bus_address*list){
	struct net_bus_address*address;
	int r=0;
	for(address=list;address;address=address->next)
		if((r=net_bus_address_kernel_add(address)))break;
	if(r)net_bus_addresses_kernel_remove(list);
	return r;
}

struct net_bus_address*net_bus_addresses_detach_owner(
	struct net_bus_link*link,const char*owner
){
	struct net_bus_address*removed=NULL;
	for(struct net_bus_address**at=&net_bus_addresses;*at;){
		struct net_bus_address*address=*at;
		if(address->dev!=link->dev||strcmp(address->owner,owner)){
			at=&address->next;
			continue;
		}
		*at=address->next;
		address->next=removed;
		removed=address;
	}
	return removed;
}

static struct net_bus_address*net_bus_addresses_detach_link(
	struct net_bus_link*link
){
	struct net_bus_address*removed=NULL;
	for(struct net_bus_address**at=&net_bus_addresses;*at;){
		struct net_bus_address*address=*at;
		if(address->dev!=link->dev){
			at=&address->next;
			continue;
		}
		*at=address->next;
		address->next=removed;
		removed=address;
	}
	return removed;
}

void net_bus_addresses_attach(struct net_bus_address*list){
	while(list){
		struct net_bus_address*address=list;
		list=list->next;
		address->next=net_bus_addresses;
		net_bus_addresses=address;
	}
}

void net_bus_addresses_remove_owner(
	struct net_bus_link*link,const char*owner
){
	struct net_bus_address*removed;
	mutex_lock_uninterruptible(&net_bus_config_lock);
	removed=net_bus_addresses_detach_owner(link,owner);
	net_bus_addresses_kernel_remove(removed);
	net_bus_addresses_destroy(removed);
	mutex_unlock(&net_bus_config_lock);
}

void net_bus_addresses_remove_link(struct net_bus_link*link){
	struct net_bus_address*removed;
	mutex_lock_uninterruptible(&net_bus_config_lock);
	removed=net_bus_addresses_detach_link(link);
	net_bus_addresses_kernel_remove(removed);
	net_bus_addresses_destroy(removed);
	mutex_unlock(&net_bus_config_lock);
}

uint64_t net_bus_addresses_deadline(void){
	uint64_t deadline=UINT64_MAX;
	for(struct net_bus_address*a=net_bus_addresses;a;a=a->next)
		if(a->valid)deadline=MIN(deadline,a->valid);
	return deadline;
}

bool net_bus_addresses_expire(uint64_t now){
	struct net_bus_address*removed=NULL;
	for(struct net_bus_address**at=&net_bus_addresses;*at;){
		struct net_bus_address*address=*at;
		if(!address->valid||address->valid>now){
			at=&address->next;
			continue;
		}
		*at=address->next;
		address->next=removed;
		removed=address;
	}
	bool changed=removed!=NULL;
	net_bus_addresses_kernel_remove(removed);
	net_bus_addresses_destroy(removed);
	return changed;
}

void net_bus_write_addresses(
	ipcbus_writer*w,const struct net_bus_link*link
){
	ipv4_address_info*v4=NULL;
	ipv6_address_info*v6=NULL;
	size_t total=0,count=0;
	char text[64];
	ipcbus_write_array_begin(w);
	if(!ipv4_address_snapshot(NULL,0,NULL,&total)&&total&&
	   (v4=calloc(total,sizeof(*v4)))&&
	   !ipv4_address_snapshot(v4,total,&count,NULL)){
		for(size_t i=0;i<count;i++)if(v4[i].ifindex==link->ifindex){
			struct net_bus_address resource={0};
			bool owned=false;
			net_bus_format_ipv4(v4[i].address,text,sizeof(text));
			mutex_lock_uninterruptible(&net_bus_config_lock);
			for(struct net_bus_address*a=net_bus_addresses;a;a=a->next)
				if(a->dev==link->dev&&a->family==4&&a->v4==v4[i].address){
					resource=*a;
					resource.next=NULL;
					resource.dev=NULL;
					owned=true;
					break;
				}
			mutex_unlock(&net_bus_config_lock);
			net_bus_write_address(w,4,text,v4[i].prefix_length,
				owned?"static":"kernel",owned?resource.owner:NULL,
				resource.preferred,resource.valid,true);
		}
	}
	free(v4);
	total=count=0;
	if(!ipv6_address_snapshot(NULL,0,NULL,&total)&&total&&
	   (v6=calloc(total,sizeof(*v6)))&&
	   !ipv6_address_snapshot(v6,total,&count,NULL)){
		for(size_t i=0;i<count;i++)if(v6[i].ifindex==link->ifindex){
			struct net_bus_address resource={0};
			bool owned=false;
			net_bus_format_ipv6(&v6[i].address,text,sizeof(text));
			mutex_lock_uninterruptible(&net_bus_config_lock);
			for(struct net_bus_address*a=net_bus_addresses;a;a=a->next)
				if(a->dev==link->dev&&a->family==6&&
				   ipv6_address_equal(&a->v6,&v6[i].address)){
					resource=*a;
					resource.next=NULL;
					resource.dev=NULL;
					owned=true;
					break;
				}
			mutex_unlock(&net_bus_config_lock);
			net_bus_write_address(w,6,text,v6[i].prefix_length,
				owned?"static":
				(v6[i].flags&IPV6_ADDRESS_F_AUTOCONF?"ra":"kernel"),
				owned?resource.owner:NULL,resource.preferred,
				resource.valid,!(v6[i].flags&
				(IPV6_ADDRESS_F_TENTATIVE|IPV6_ADDRESS_F_DADFAILED)));
		}
	}
	free(v6);
	ipcbus_write_array_end(w);
}

void net_bus_write_ra_dns(
	ipcbus_writer*w,const struct net_bus_link*link
){
	ipv6_dns_info*dns=NULL;
	size_t total=0,count=0;
	uint64_t now=0;
	char text[64];
	(void)net_bus_boot_time_ms(&now);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"servers");
	ipcbus_write_array_begin(w);
	if(!ipv6_dns_snapshot(NULL,0,NULL,&total)&&total&&
	   (dns=calloc(total,sizeof(*dns)))&&
	   !ipv6_dns_snapshot(dns,total,&count,NULL)){
		for(size_t i=0;i<count;i++)if(dns[i].ifindex==link->ifindex){
			ipcbus_write_map_begin(w);
			net_bus_format_ipv6(&dns[i].server,text,sizeof(text));
			ipcbus_write_key(w,"address");
			ipcbus_write_string(w,text);
			ipcbus_write_key(w,"port");
			ipcbus_write_int(w,53);
			ipcbus_write_key(w,"link");
			ipcbus_write_string(w,link->id);
			if(dns[i].lifetime!=IPV6_LIFETIME_FOREVER){
				ipcbus_write_key(w,"valid_until_ms");
				ipcbus_write_int(w,now+
					(uint64_t)dns[i].lifetime*1000ULL);
			}
			ipcbus_write_map_end(w);
		}
	}
	free(dns);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"search");
	ipcbus_write_array_begin(w);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

int net_bus_addresses_add(struct net_bus_link*link){
	(void)link;
	return 0;
}

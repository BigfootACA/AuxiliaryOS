/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_NETWORK_BUS_H
#define _KERNEL_NETWORK_BUS_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/sync.h>

#define NET_BUS_PATH "/kernel/network"
#define NET_BUS_VERSION 1
#define NET_BUS_LINKS_MAX 128U
#define NET_BUS_NAME_MAX 48U

struct net_bus_link;

struct net_bus_link{
	struct net_bus_link*next;
	net_device*dev;
	uint32_t ifindex;
	uint32_t incarnation;
	char id[NET_BUS_NAME_MAX];
	char path[96];
	ipcbus_kproperty*info;
	ipcbus_kproperty*state;
	ipcbus_kproperty*addresses;
	ipcbus_kproperty*routes;
	ipcbus_kproperty*neighbours;
	ipcbus_kproperty*ra_dns;
	ipcbus_kmethod*set_link;
	ipcbus_kmethod*set_ipv6;
	ipcbus_kmethod*apply;
	ipcbus_kmethod*set_neighbour;
	ipcbus_kmethod*delete_neighbour;
	ipcbus_kmethod*release;
	unsigned refs;
	bool removed;
	bool accept_ra;
	bool autoconf;
	bool accept_ra_default;
	uint32_t default_metric;
};

extern struct net_bus_link*net_bus_links;
extern uint64_t net_bus_generation;
extern bool net_bus_ready;
extern mutex net_bus_config_lock;
extern mutex net_bus_lock;

extern int net_bus_link_find(
	ipcbus_view request,net_device**dev,struct net_bus_link**link
);
extern void net_bus_link_changed(net_device*dev,const char*kind);
extern void net_bus_generation_bump(void);
extern int net_bus_links_init(void);
extern int net_bus_link_create(net_device*dev,struct net_bus_link**out);
extern void net_bus_link_put(struct net_bus_link*link);
extern int net_bus_link_objects_add(struct net_bus_link*link);
extern void net_bus_link_objects_remove(struct net_bus_link*link);
extern int net_bus_addresses_add(struct net_bus_link*link);
extern int net_bus_routes_add(struct net_bus_link*link);
extern int net_bus_neighbours_add(struct net_bus_link*link);
extern void net_bus_write_addresses(
	ipcbus_writer*w,const struct net_bus_link*link
);
extern void net_bus_write_routes(
	ipcbus_writer*w,const struct net_bus_link*link
);
extern void net_bus_write_neighbours(
	ipcbus_writer*w,const struct net_bus_link*link
);
extern void net_bus_write_ra_dns(
	ipcbus_writer*w,const struct net_bus_link*link
);
extern void net_bus_resources_remove(
	struct net_bus_link*link,const char*owner
);
extern void net_bus_resources_remove_link(struct net_bus_link*link);
extern void net_bus_resources_expire(void);
extern int net_bus_owner_check(ipcbus_kcall*call,const char*owner);
extern bool net_bus_admin(ipcbus_kcall*call);
extern uint64_t net_bus_owner_token(const char*owner);

static inline int net_bus_status(int status){
	return status>0?-status:status;
}
struct net_bus_address;
struct net_bus_route;
extern int net_bus_addresses_prepare(struct net_bus_link*link,
	ipcbus_view request,const char*owner,struct net_bus_address**out);
extern void net_bus_addresses_destroy(struct net_bus_address*list);
extern void net_bus_addresses_kernel_remove(struct net_bus_address*list);
extern int net_bus_addresses_kernel_add(struct net_bus_address*list);
extern int net_bus_addresses_kernel_restore(struct net_bus_address*list);
extern struct net_bus_address*net_bus_addresses_detach_owner(
	struct net_bus_link*link,const char*owner);
extern void net_bus_addresses_attach(struct net_bus_address*list);
extern int net_bus_routes_prepare(struct net_bus_link*link,
	ipcbus_view request,const char*owner,struct net_bus_route**out);
extern void net_bus_routes_destroy(struct net_bus_route*list);
extern void net_bus_routes_kernel_remove(struct net_bus_route*list);
extern int net_bus_routes_kernel_add(struct net_bus_route*list);
extern int net_bus_routes_kernel_restore(struct net_bus_route*list);
extern struct net_bus_route*net_bus_routes_detach_owner(
	struct net_bus_link*link,const char*owner);
extern void net_bus_routes_attach(struct net_bus_route*list);
extern void net_bus_addresses_remove_owner(
	struct net_bus_link*link,const char*owner
);
extern void net_bus_addresses_expire(void);
extern void net_bus_routes_remove_owner(
	struct net_bus_link*link,const char*owner
);
extern void net_bus_routes_expire(void);
extern void net_bus_addresses_remove_link(struct net_bus_link*link);
extern void net_bus_routes_remove_link(struct net_bus_link*link);
extern int net_bus_route_get(ipcbus_kcall*call,void*priv);
extern void net_bus_owners_gone(uint64_t bus);
extern int net_bus_sockets(ipcbus_kcall*call,void*priv);

extern void net_bus_write_kernel(ipcbus_writer*w,const net_device*dev);
extern void net_bus_write_link_info(
	ipcbus_writer*w,const struct net_bus_link*link
);
extern void net_bus_write_link_state(
	ipcbus_writer*w,const struct net_bus_link*link
);
extern void net_bus_write_address(ipcbus_writer*w,unsigned family,
	const char*address,unsigned prefix,const char*origin,const char*owner,
	uint64_t preferred,uint64_t valid);
extern void net_bus_write_route(ipcbus_writer*w,unsigned family,
	const char*destination,const char*gateway,const char*source,
	unsigned prefix,unsigned metric,const char*origin,const char*owner,
	uint64_t valid);
extern void net_bus_write_error(ipcbus_writer*w,const char*name,
	const char*message);
extern bool net_bus_arg_int(ipcbus_view view,const char*name,
	int64_t min,int64_t max,int64_t*out);
extern const char*net_bus_arg_string(ipcbus_view view,const char*name,
	size_t*length);
extern bool net_bus_arg_bool(ipcbus_view view,const char*name,bool*out);
extern int net_bus_parse_ipv4(const char*text,uint32_t*address);
extern int net_bus_parse_cidr4(const char*text,uint32_t*address,
	unsigned*prefix);
extern int net_bus_parse_ipv6(const char*text,struct in6_addr*address);
extern int net_bus_parse_cidr6(const char*text,struct in6_addr*address,
	unsigned*prefix);
extern void net_bus_format_ipv4(uint32_t address,char*text,size_t size);
extern void net_bus_format_ipv6(const struct in6_addr*address,
	char*text,size_t size);
extern bool net_bus_boot_time_ms(uint64_t*value);

#endif

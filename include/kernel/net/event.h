/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NET_EVENT_H
#define _KERNEL_NET_EVENT_H
#include<kernel/core/initdata.h>

struct net_device;

typedef enum netdev_event_type{
	NETDEV_EVENT_ADD,
	NETDEV_EVENT_REMOVE,
	NETDEV_EVENT_CHANGE,
	NETDEV_EVENT_ADMIN,
	NETDEV_EVENT_MAC,
	NETDEV_EVENT_ADDRESS,
	NETDEV_EVENT_ROUTE,
	NETDEV_EVENT_NEIGHBOUR,
	NETDEV_EVENT_RA_DNS,
}netdev_event_type;

typedef struct netdev_event{
	netdev_event_type type;
	struct net_device*dev;
	const char*kind;
}netdev_event;

typedef struct netdev_event_observer{
	const char*name;
	void(*event)(const netdev_event*event);
}netdev_event_observer;

#define REGISTER_NETDEV_EVENT_OBSERVER(_name,_observer) \
	INITDATA(netdev_event_observer_##_name,INITDATA_NET_OBSERVER,&(_observer))

extern void netdev_event_raise(
	struct net_device*dev,netdev_event_type type,const char*kind
);

#endif

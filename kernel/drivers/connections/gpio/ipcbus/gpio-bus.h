/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_GPIO_IPCBUS_H
#define KERNEL_DRIVERS_CONNECTIONS_GPIO_IPCBUS_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include"../lease.h"

#define GPIO_BUS_PATH "/kernel/gpio"

struct gpio_bus_session;

struct gpio_bus{
	struct gpio_bus*next;
	gpio_chip*chip;
	char path[256];
	char device[256];
	uint32_t instance;
	uint64_t generation;
	bool removed;
	ipcbus_kproperty*device_prop;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*lines;
	ipcbus_kproperty*generation_prop;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*snapshot;
	ipcbus_kmethod*request;
	ipcbus_kchannel*changed;
	struct gpio_bus_session*sessions;
};

struct gpio_bus_session{
	struct gpio_bus_session*next;
	struct gpio_bus*bus;
	char path[256];
	uint64_t owner_bus;
	uint32_t instance;
	uint64_t token;
	uint64_t generation;
	uint64_t lost;
	uint64_t sequence;
	uint64_t flags;
	uint32_t debounce_us;
	struct gpio_lease lease;
	mutex io_lock;
	spinlock event_lock;
	struct completion destroy_done;
	task*worker;
	work_struct destroy_work;
	unsigned refs;
	bool work_queued;
	bool linked;
	bool stopping;
	bool closed;
	bool destroying;
	ipcbus_kproperty*owner_bus_prop;
	ipcbus_kproperty*state;
	ipcbus_kproperty*configuration;
	ipcbus_kproperty*values;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*set_values;
	ipcbus_kmethod*reconfigure;
	ipcbus_kmethod*close;
	ipcbus_kchannel*events;
	ipcbus_kwatch*watch;
};

extern mutex gpio_bus_lock;

extern int gpio_bus_arg_int(ipcbus_view view,const char*name,
	int64_t min,int64_t max,int64_t*out);
extern bool gpio_bus_arg_bool(ipcbus_view view,const char*name,bool*out);
extern const char*gpio_bus_arg_string(ipcbus_view view,const char*name);
extern int gpio_bus_check_keys(ipcbus_view request,const char*const*keys,
	size_t nkeys);
extern void gpio_bus_write_capabilities(ipcbus_writer*w,
	const char*const*properties,size_t nproperties,
	const char*const*writable,size_t nwritable,
	const char*const*methods,size_t nmethods,
	const char*const*channels,size_t nchannels);
extern const char*gpio_bus_bias_name(uint64_t flags);
extern const char*gpio_bus_drive_name(uint64_t flags);
extern const char*gpio_bus_edge_name(uint64_t flags);
extern int gpio_bus_session_request(ipcbus_kcall*call,struct gpio_bus*bus);
extern void gpio_bus_session_destroy(struct gpio_bus_session*session);

#endif

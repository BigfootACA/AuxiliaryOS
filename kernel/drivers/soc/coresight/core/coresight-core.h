/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_SOC_CORESIGHT_CORE_H
#define _KERNEL_DRIVERS_SOC_CORESIGHT_CORE_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/core/driver.h>
#include<kernel/bus/amba.h>
#include<kernel/soc/coresight.h>
#include<platform.h>

typedef struct coresight_connection{
	fdt*holder;
	int remote_node;
	unsigned local_out_port;
	unsigned remote_in_port;
}coresight_connection;

struct coresight_device{
	device*dev;
	amba_device*amba;
	coresight_dev_type type;
	const coresight_ops*ops;
	void*private;
	coresight_connection*connections;
	size_t connection_count;
	unsigned active_paths;
	bool registered;
	coresight_device*next;
};

struct coresight_path{
	coresight_device*devices[CORESIGHT_MAX_PATH];
	unsigned in_ports[CORESIGHT_MAX_PATH];
	unsigned out_ports[CORESIGHT_MAX_PATH];
	bool active[CORESIGHT_MAX_PATH];
	size_t count;
};

extern spinlock coresight_lock_global;
extern coresight_device*coresight_devices;
extern uint64_t coresight_trace_ids[2];
extern int coresight_parse_graph(device*dev,coresight_connection**connections,size_t*connection_count);
extern coresight_device*coresight_find_node_locked(fdt*holder,int node);

#endif

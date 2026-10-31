/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SOC_DVFS_H
#define _KERNEL_SOC_DVFS_H
#include<defines.h>
#include<kernel/ipc/kobject-bus.h>

enum dvfs_property{
	DVFS_GOVERNOR,
	DVFS_AVAILABLE,
	DVFS_MIN,
	DVFS_MAX,
	DVFS_CUR,
	DVFS_DEVICE,
	DVFS_INSTANCE,
	DVFS_CPUS,
	DVFS_OPPS,
	DVFS_LIMITS,
	DVFS_PROPERTIES,
};

typedef struct dvfs_status{
	const char*governor;
	const char*available;
	uint64_t min,max,cur;
}dvfs_status;

typedef struct dvfs_interface{
	char path[64];
	kobject_bus*object;
	int(*write)(void*data,unsigned property,ipcbus_view value);
	int(*read_cpus)(void*data,ipcbus_writer*w);
	int(*read_opps)(void*data,ipcbus_writer*w);
	void*data;
	struct device*device;
	dvfs_status published;
	unsigned pending;
}dvfs_interface;

extern int dvfs_interface_register(dvfs_interface*bus,const dvfs_status*status);
extern void dvfs_interface_unregister(dvfs_interface*bus);
/* Caller serializes publication with policy changes. */
extern int dvfs_interface_update(dvfs_interface*bus,const dvfs_status*status);
extern int dvfs_interface_refresh(dvfs_interface*bus,unsigned property);
extern int dvfs_parse_limits(ipcbus_view value,uint64_t*min,uint64_t*max);
extern uint64_t dvfs_scale(uint64_t value,unsigned util,unsigned scale);
extern bool dvfs_in_atomic(void);
#endif

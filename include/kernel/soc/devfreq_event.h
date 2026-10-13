/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DEVFREQ_EVENT_H
#define _KERNEL_DEVFREQ_EVENT_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct devfreq_event_device devfreq_event_device;
typedef struct devfreq_event_desc devfreq_event_desc;
typedef struct devfreq_event_ops devfreq_event_ops;
typedef struct devfreq_event_data devfreq_event_data;

struct devfreq_event_data{
	uint64_t load_count;
	uint64_t total_count;
};

struct devfreq_event_ops{
	int(*enable)(devfreq_event_device*event);
	int(*disable)(devfreq_event_device*event);
	int(*reset)(devfreq_event_device*event);
	int(*set_event)(devfreq_event_device*event);
	int(*get_event)(devfreq_event_device*event,devfreq_event_data*data);
};

struct devfreq_event_desc{
	const char*name;
	uint32_t event_type;
	void*driver_data;
	const devfreq_event_ops*ops;
};

struct devfreq_event_device{
	device*dev;
	const devfreq_event_desc*desc;
	mutex lock;
	unsigned enable_count;
	unsigned users;
	devfreq_event_device*next;
	bool registered;
	bool unregistering;
};

extern int devfreq_event_register(
	devfreq_event_device*event,device*dev,const devfreq_event_desc*desc
);
extern int devfreq_event_unregister(devfreq_event_device*event);
extern devfreq_event_device*devfreq_event_get_by_phandle(
	device*consumer,const char*property,unsigned index
);
extern int devfreq_event_get_count(device*consumer,const char*property);
extern void devfreq_event_put(devfreq_event_device*event);
extern int devfreq_event_enable(devfreq_event_device*event);
extern int devfreq_event_disable(devfreq_event_device*event);
extern bool devfreq_event_is_enabled(devfreq_event_device*event);
extern int devfreq_event_set(devfreq_event_device*event);
extern int devfreq_event_get(devfreq_event_device*event,devfreq_event_data*data);
extern int devfreq_event_reset(devfreq_event_device*event);

static inline void*devfreq_event_get_drvdata(devfreq_event_device*event){
	return event&&event->desc?event->desc->driver_data:NULL;
}

#endif

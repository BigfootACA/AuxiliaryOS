/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_BACKLIGHT_H
#define _KERNEL_BACKLIGHT_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef union of_node of_node;
typedef struct backlight_device backlight_device;
typedef struct backlight_ops backlight_ops;

typedef enum backlight_type{
	BACKLIGHT_RAW,
	BACKLIGHT_PLATFORM,
	BACKLIGHT_FIRMWARE,
}backlight_type;

typedef enum backlight_scale{
	BACKLIGHT_SCALE_UNKNOWN,
	BACKLIGHT_SCALE_LINEAR,
	BACKLIGHT_SCALE_NON_LINEAR,
}backlight_scale;

struct backlight_ops{
	int(*set_brightness)(backlight_device*backlight,unsigned brightness);
	int(*get_brightness)(backlight_device*backlight,unsigned*brightness);
	int(*update_status)(backlight_device*backlight);
};

struct backlight_device{
	const char*name;
	device*dev;
	const backlight_ops*ops;
	backlight_type type;
	void*private;
	unsigned brightness;
	unsigned max_brightness;
	unsigned users;
	/* Held panel links, including a panel that owns its own provider. */
	uint64_t panel_links;
	unsigned sysfs_callbacks;
	mutex lock;
	wait_queue sysfs_wait;
	struct sysfs_attribute**sysfs_files;
	size_t sysfs_count;
	/* Published ipcbus object, owned by the subsystem. */
	void*ipcbus;
	backlight_device*next;
	bool registered;
	bool enabled;
	int bl_power;
	backlight_scale scale;
	bool unregistering;
};

extern int backlight_device_register(backlight_device*backlight);
extern int backlight_panel_device_register(backlight_device*backlight);
extern void backlight_panel_link(backlight_device*backlight,bool attach);
extern int backlight_device_unregister(backlight_device*backlight);
extern backlight_device*backlight_find_by_node(const of_node*node);
extern backlight_device*backlight_get_by_node(const of_node*node);
extern backlight_device*backlight_get_by_phandle(
	device*consumer,const char*property
);
extern int backlight_put(backlight_device*backlight);
extern int backlight_set_brightness(backlight_device*backlight,unsigned brightness);
extern int backlight_get_brightness(backlight_device*backlight,unsigned*brightness);
extern int backlight_update_status(backlight_device*backlight);
extern int backlight_enable(backlight_device*backlight);
extern int backlight_disable(backlight_device*backlight);
extern void backlight_ipcbus_register(backlight_device*backlight);
extern void backlight_ipcbus_unregister(backlight_device*backlight);
extern void backlight_ipcbus_changed(backlight_device*backlight,bool route_changed);

#endif

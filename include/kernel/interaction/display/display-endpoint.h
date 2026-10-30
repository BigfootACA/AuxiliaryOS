/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_INTERACTION_DISPLAY_ENDPOINT_H
#define KERNEL_INTERACTION_DISPLAY_ENDPOINT_H

#include<kernel/interaction/display/display-core.h>
#include<kernel/core/initdata.h>

typedef struct display_endpoint display_endpoint;

#define DISPLAY_RECORD_PATH_MAX 512U

typedef struct display_record{
	uint64_t id;
	uint64_t generation;
	uint64_t mode_generation;
	char device_id[64];
	char driver_id[64];
	char name[256];
	/* Stable firmware/Open Firmware identity of the backing display path. */
	char physical_path[DISPLAY_RECORD_PATH_MAX];
	char bus_path[DISPLAY_RECORD_PATH_MAX];
	uint64_t bus_address;
	uint64_t bus_length;
	size_t mode_count;
	size_t current_mode;
	bool connected;
}display_record;

typedef struct display_access{
	display_endpoint*endpoint;
	device*device;
	screen*screen;
}display_access;

/* Observers only enqueue work; never reenter endpoint operations from a notification. */
typedef void(*display_inventory_observer)(uint64_t generation);
#define REGISTER_DISPLAY_OBSERVER(_name,_callback) \
	INITDATA(display_observer_##_name,INITDATA_DISPLAY_OBSERVER,_callback)

extern uint64_t display_inventory_generation(void);
extern int display_inventory_snapshot(display_record*records,size_t capacity,size_t*written,size_t*total);
extern display_endpoint*display_endpoint_get_by_id(uint64_t id);
extern display_endpoint*display_endpoint_ref(display_endpoint*endpoint);
extern void display_endpoint_put(display_endpoint*endpoint);
/* Copied identity/modes remain readable after unplug, without pinning hardware. */
extern int display_endpoint_record_get(display_endpoint*endpoint,display_record*record);
extern int display_endpoint_mode_get(display_endpoint*endpoint,size_t index,display_mode*mode);
/*
 * A successful short access holds the endpoint's sleepable operation mutex and
 * a screen reference until end, and cannot be nested or transferred to another
 * thread. It protects hardware lifetime, not storage/mode stability: take the
 * screen lock and check changing/flushing before touching its mutable pixels.
 * Guest mappings need an independent storage/revocation contract.
 */
extern int display_endpoint_access_begin(display_endpoint*endpoint,display_access*access);
extern void display_endpoint_access_end(display_access*access);
extern int display_endpoint_mode_set(display_endpoint*endpoint,size_t index);
extern int display_endpoint_refresh(display_endpoint*endpoint,const area*dirty);

#endif

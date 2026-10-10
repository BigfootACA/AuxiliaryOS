/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_DISPLAY_ENDPOINT_PRIVATE_H
#define KERNEL_DRIVERS_DISPLAY_ENDPOINT_PRIVATE_H

#include<kernel/interaction/display/display-endpoint.h>
#include<kernel/interaction/display/display-surface.h>

struct display_endpoint{
	display_endpoint*next;
	display_record record;
	display_mode*modes;
	device*backing;
	display_surface*surfaces;
	display_surface*active_surface;
	size_t surface_count;
	spinlock metadata_lock;
	mutex access_lock;
	unsigned references;
	bool published;
	bool suspended;
};

extern display_endpoint*display_endpoint_prepare(device*dev,const display_mode*modes,size_t count,size_t current);
extern void display_endpoint_publish(display_device*display);
extern int display_endpoint_suspend(display_endpoint*endpoint);
extern void display_endpoint_resume(display_endpoint*endpoint);
extern void display_endpoint_detach(display_device*display);
extern void display_endpoint_mode_changed(display_device*display,size_t index,uint64_t mode_generation);
/* Caller holds the endpoint access mutex and has gated new access. */
extern int display_surfaces_detach(display_endpoint*endpoint);

#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DISPLAY_FRAME_PRIVATE_H
#define KERNEL_DISPLAY_FRAME_PRIVATE_H

#include<kernel/interaction/display/display-frame.h>

struct display_frame_clock{
	spinlock lock;
	display_frame_state state;
	display_frame_listener*listeners;
	work_struct work;
	delayed_work fallback;
	uint64_t fallback_deadline_ns;
	size_t count;
	bool stopping;
};

extern int display_frame_init(display_device*display);
extern void display_frame_destroy(display_device*display);
extern void display_frame_disconnect(display_device*display);
extern void display_frame_mode_changed(display_device*display);
extern void display_frame_bus_remove(device*dev);
/* Publish a changed output rotation to watchers of its Rotation property. */
extern void display_frame_bus_rotation_changed(device*dev);

#endif

/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_CORE_DISPLAY_DISPLAY_CORE_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_CORE_DISPLAY_DISPLAY_CORE_H

#define TAG "display"

#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<limits.h>
#include<string.h>
#include<stdio.h>
#include<stdlib.h>
#include<libfdt.h>
#include<errno.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/atomic.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include<kernel/tty/serial.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/gfx2d.h>

struct display_layer{
	/* Keep screen first so its flush callback can recover the layer. */
	screen screen;
	display_device*display;
	display_layer*next;
	atomic_t references;
	display_layer_state state;
	gfx_bo*bo;
	const void*owner;
	void*scanout_buffer;
	void*fallback_buffer;
	size_t scanout_length;
	size_t fallback_length;
	display_layer_storage_changed_fn storage_changed;
	uint64_t sequence;
	/* screen.generation as the buffer of now came */
	uint64_t surface_generation;
	uint32_t id;
	bool registered;
	bool primary;
	bool direct;
	/* A flush of its own has told the clients of the first frame. */
	bool first_frame_told;
	void*overlay_under;
	size_t overlay_under_size;
	size_t overlay_under_stride;
	uint64_t overlay_under_width;
	uint64_t overlay_under_height;
	int64_t overlay_under_x;
	int64_t overlay_under_y;
	bool overlay_under_valid;
};

extern display_device*display_from_device(device*dev);
/* Publish rotation and scanout size together; screen.lock held, or not yet published. */
extern void display_geometry_publish(display_device*display);
/* How the last turn of a rotated output ran: on a 2D engine, or why on the CPU. */
extern int display_rotation_last_turn(const display_device*display,bool*hardware,int*fallback);
extern display_layer*display_layer_valid(display_layer*layer);
extern bool display_layer_owner_matches(const display_layer*layer,const void*owner);
extern bool display_hardware_layers(const display_device*display);
extern display_layer*display_primary_locked(display_device*display);
extern bool display_primary_eligible_locked(
	const display_device*display,const display_layer*layer,const display_layer_state*state,size_t layer_count
);
extern int display_primary_switch_locked(display_device*display,display_layer*layer,bool direct);
extern bool display_layer_map_area(const display_device*display,const display_layer*layer,const area*source,area*dest);
/*
 * Set or clear a rotation setting, retrying while the output is busy, until it
 * applies, the retries run out (EBUSY) or *stop becomes true.
 */
extern int display_rotation_config_set(device*dev,bool enabled,uint32_t degrees,const bool*stop);
extern bool display_layer_map_scanout(const display_device*display,const display_layer*layer,const area*source,area*dest);
extern bool display_layer_state_equal(const display_layer_state*left,const display_layer_state*right);
extern int display_damage_layer_locked(display_device*display,display_layer*layer,const area*local);
extern int display_layer_screen_flush(screen*scr,const area*dirty);
extern void display_layer_screen_flushed(screen*scr,int result);
extern void display_layer_screen_release(screen*scr);
extern int display_layer_set_overlay_position(display_layer*layer,int64_t x,int64_t y);
extern void display_clients_schedule(display_device*display);
extern int display_fenced_invalidate(display_device*display);

#endif

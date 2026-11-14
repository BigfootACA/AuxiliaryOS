/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_INTERACTION_DISPLAY_CORE_FBDEV_H
#define _KERNEL_DRIVERS_INTERACTION_DISPLAY_CORE_FBDEV_H

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/sync.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>

#define FBDEV_MAJOR 29
#define FBDEV_LAYER_ID_BASE UINT32_C(0x40000000)

typedef struct fbdev fbdev;

struct fbdev{
	mutex lock;
	device*display;
	display_layer*layer;
	screen*screen;
	void*ipcbus;
	void*allocation;
	dma_addr_t allocation_dma;
	/* The device the hardware allocation came from. */
	device*dma_dev;
	size_t size;
	size_t map_size;
	size_t width;
	size_t height;
	size_t stride;
	size_t open_count;
	color_format format;
	unsigned index;
	const void*backend_owner;
	uint64_t backend_bus;
	bool registered;
	bool unregistering;
	bool teardown_complete;
	bool dma_allocation;
	bool backend_is_bus;
	bool blanked;
	uint64_t map_generation;
};

typedef struct fbdev_info{
	size_t width,height,stride,size;
	unsigned bits_per_pixel;
	color_format format;
	bool blanked;
}fbdev_info;

extern const file_operations fbdev_fops;
extern int fbdev_lock(file*fo,fbdev**result);
extern int fbdev_refresh(fbdev*fb);
extern int fbdev_set_state(fbdev*fb,const display_layer_state*state);
extern int fbdev_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result);
extern void fbdev_storage_changed(display_layer*layer,const void*owner);
extern int fbdev_backend_acquire(fbdev*fb,const void*owner,uint64_t bus,bool bus_owner,const char*name);
extern void fbdev_backend_release(fbdev*fb,const void*owner);
extern int fbdev_info_get(fbdev*fb,fbdev_info*info);
extern int fbdev_pixels_read(fbdev*fb,size_t offset,void*buffer,size_t length,size_t*done);
extern int fbdev_pixels_write(fbdev*fb,size_t offset,const void*buffer,size_t length,size_t*done);
extern int fbdev_blank(fbdev*fb,bool blank);
extern int fbdev_pan(fbdev*fb,size_t xoffset,size_t yoffset);
extern int fb_ipcbus_register(fbdev*fb);
extern void fb_ipcbus_unregister(fbdev*fb);
extern void fbdev_kiosk_guard_transition(void);

#endif

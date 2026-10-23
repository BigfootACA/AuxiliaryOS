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
	void*allocation;
	dma_addr_t allocation_dma;
	size_t size;
	size_t map_size;
	size_t width;
	size_t height;
	size_t stride;
	size_t open_count;
	color_format format;
	unsigned index;
	bool registered;
	bool unregistering;
	bool teardown_complete;
	bool dma_allocation;
};

extern const file_operations fbdev_fops;
extern int fbdev_lock(file*fo,fbdev**result);
extern int fbdev_refresh(fbdev*fb);
extern int fbdev_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result);
extern void fbdev_storage_changed(display_layer*layer,const void*owner);

#endif

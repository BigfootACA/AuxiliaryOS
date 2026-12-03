/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_VIDEO_WINDOW_PRESENT_H
#define KERNEL_VIDEO_WINDOW_PRESENT_H

#include<kernel/interaction/display/display-present.h>

extern bool window_display_manager(device*dev,uint64_t bus);
extern bool window_display_manager_token(device*dev,uint64_t bus,uint64_t*epoch);
extern int window_display_bo(device*dev,uint64_t bus,const char*path,uint32_t client,
	uint32_t id,gfx_bo**bo);
extern int window_display_fence(device*dev,uint64_t bus,const char*path,uint32_t client,
	uint64_t sequence,display_fence**fence);

#endif

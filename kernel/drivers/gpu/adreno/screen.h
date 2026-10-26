/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_SCREEN_H
#define KERNEL_DRIVERS_GPU_ADRENO_SCREEN_H

#include<kernel/interaction/display/display.h>

typedef struct adreno_screen_update{
	screen*output;
	void*buffer;
	screen_info info;
	area rect;
}adreno_screen_update;

extern int adreno_screen_begin(screen*output,const area*rect,adreno_screen_update*update);
extern int adreno_screen_source(const adreno_screen_update*update,void*target,const void*source,size_t size);
extern int adreno_screen_commit(const adreno_screen_update*update,const void*pixels,int result);

#endif

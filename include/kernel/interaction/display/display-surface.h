/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_INTERACTION_DISPLAY_SURFACE_H
#define KERNEL_INTERACTION_DISPLAY_SURFACE_H

#include<kernel/interaction/display/display-endpoint.h>

typedef struct display_surface display_surface;

/* Storage belongs to the caller and must outlive successful destroy. No persistent hardware pin. */
extern int display_surface_create(
	display_endpoint*endpoint,void*buffer,size_t length,size_t width,size_t height,size_t stride,
	color_format format,display_surface**surface
);
extern int display_surface_destroy(display_surface*surface);
/* Explicit foreground selection; periodic refresh never changes foreground ownership. */
extern int display_surface_activate(display_surface*surface);
extern int display_surface_refresh(display_surface*surface,const area*dirty);
extern bool display_surface_active(display_surface*surface);

#endif

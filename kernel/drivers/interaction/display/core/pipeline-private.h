/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_CORE_PIPELINE_PRIVATE_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_CORE_PIPELINE_PRIVATE_H

#include<kernel/interaction/display/display.h>

extern bool display_pipeline_route_valid_locked(
	display_plane*plane,display_crtc*crtc,display_encoder*encoder
);
extern bool display_pipeline_plane_route_valid_locked(
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc
);
extern bool display_pipeline_encoder_route_valid_locked(
	display_pipeline*pipeline,display_crtc*crtc,display_encoder*encoder
);
extern void display_pipeline_routes_remove_object_locked(
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,
	display_encoder*encoder
);

#endif

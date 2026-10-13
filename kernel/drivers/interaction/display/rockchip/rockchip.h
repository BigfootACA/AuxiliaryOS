/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_ROCKCHIP_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_ROCKCHIP_H

#include<stdint.h>
#include<kernel/interaction/display/display.h>

typedef enum rockchip_display_output_if{
	ROCKCHIP_DISPLAY_OUTPUT_NONE,
	ROCKCHIP_DISPLAY_OUTPUT_HDMI,
	ROCKCHIP_DISPLAY_OUTPUT_EDP,
	ROCKCHIP_DISPLAY_OUTPUT_DP,
	ROCKCHIP_DISPLAY_OUTPUT_DSI,
}rockchip_display_output_if;

extern display_pipeline*rockchip_display_pipeline(void);
extern int rockchip_display_find_endpoint(device*encoder,uint32_t input_port,display_plane**plane,display_crtc**crtc,unsigned*vp_id);
extern int rockchip_display_select_output(display_crtc*crtc,rockchip_display_output_if output,unsigned port);

/* Legacy VOP backend hooks used by the common VOP/VOP2 dispatcher. */
extern display_pipeline*rockchip_vop_pipeline(void);
extern int rockchip_vop_find_endpoint(device*encoder,uint32_t input_port,display_plane**plane,display_crtc**crtc,unsigned*vp_id);
extern int rockchip_vop_select_output(display_crtc*crtc,rockchip_display_output_if output,unsigned port);

#endif

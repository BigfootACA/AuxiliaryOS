/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVER_DW_DP_H
#define _KERNEL_DRIVER_DW_DP_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/phy.h>

typedef struct dw_dp dw_dp;
typedef struct dw_dp_plat_data dw_dp_plat_data;
typedef struct dw_dp_output_ops dw_dp_output_ops;

typedef enum dw_dp_pixel_mode{
	DW_DP_SINGLE_PIXEL,
	DW_DP_DUAL_PIXEL,
	DW_DP_QUAD_PIXEL,
}dw_dp_pixel_mode;

struct dw_dp_output_ops{
	int(*mode_valid)(void*private,const display_timing*timing);
	int(*enable)(void*private,const display_timing*timing);
	void(*disable)(void*private);
};

struct dw_dp_plat_data{
	const char*output_name;
	uint32_t max_link_rate_khz;
	unsigned max_lanes;
	dw_dp_pixel_mode pixel_mode;
	phy*dp_phy;
	void*private;
	const dw_dp_output_ops*output_ops;
};

extern int dw_dp_bind(
	dw_dp**controller,display_output*output,device*dev,void*registers,size_t register_length,unsigned irq,
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,const dw_dp_plat_data*data
);
extern int dw_dp_unbind(dw_dp*controller);

#endif

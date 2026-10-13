/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVER_ANALOGIX_DP_H
#define _KERNEL_DRIVER_ANALOGIX_DP_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/phy.h>

typedef struct analogix_dp analogix_dp;
typedef struct analogix_dp_plat_data analogix_dp_plat_data;
typedef struct analogix_dp_output_ops analogix_dp_output_ops;

struct analogix_dp_output_ops{
	int(*mode_valid)(void*private,const display_timing*timing);
	int(*enable)(void*private,const display_timing*timing);
	void(*disable)(void*private);
};

struct analogix_dp_plat_data{
	const char*output_name;
	uint32_t max_link_rate_khz;
	unsigned max_lanes;
	phy*dp_phy;
	void*private;
	const analogix_dp_output_ops*output_ops;
	bool edp;
	bool ssc;
	bool force_hpd;
};

extern int analogix_dp_bind(
	analogix_dp**controller,display_output*output,device*dev,void*registers,size_t register_length,unsigned irq,
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,const analogix_dp_plat_data*data
);
extern int analogix_dp_unbind(analogix_dp*controller);

#endif

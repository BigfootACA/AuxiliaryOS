/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_INTERACTION_DISPLAY_BRIDGE_DW_HDMI_QP_H
#define _KERNEL_DRIVERS_INTERACTION_DISPLAY_BRIDGE_DW_HDMI_QP_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/phy.h>

typedef struct dw_hdmi_qp dw_hdmi_qp;
typedef struct dw_hdmi_qp_plat_data dw_hdmi_qp_plat_data;

struct dw_hdmi_qp_plat_data{
	const char*output_name;
	uint32_t max_pixel_clock_khz;
	uint64_t ref_clk_rate;
	void*private;
	phy*hdmi_phy;
	bool no_hpd;
	display_connector_status(*read_hpd)(void*private);
	int(*mode_valid)(void*private,const display_timing*timing);
	int(*enable)(void*private,const display_timing*timing);
	void(*disable)(void*private);
};

extern int dw_hdmi_qp_bind(
	dw_hdmi_qp**controller,display_output*output,device*dev,
	void*registers,size_t register_length,unsigned main_irq,
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,
	const dw_hdmi_qp_plat_data*data
);
extern int dw_hdmi_qp_unbind(dw_hdmi_qp*hdmi);

#endif

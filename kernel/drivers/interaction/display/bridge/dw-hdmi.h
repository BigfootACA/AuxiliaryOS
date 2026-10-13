/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_INTERACTION_DISPLAY_BRIDGE_DW_HDMI_H
#define _KERNEL_DRIVERS_INTERACTION_DISPLAY_BRIDGE_DW_HDMI_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/phy.h>

typedef struct dw_hdmi dw_hdmi;
typedef struct dw_hdmi_plat_data dw_hdmi_plat_data;

struct dw_hdmi_plat_data{
	const char*output_name;
	uint32_t max_pixel_clock_khz;
	/* Logical DW-HDMI registers may be byte- or word-spaced. */
	uint8_t reg_stride;
	void*private;
	phy*hdmi_phy;
	int(*mode_valid)(void*private,const display_timing*timing);
	int(*enable)(void*private,const display_timing*timing);
	void(*disable)(void*private);
};

extern int dw_hdmi_bind(
	dw_hdmi**controller,display_output*output,device*dev,
	void*registers,size_t register_length,unsigned irq,
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,
	const dw_hdmi_plat_data*data
);
extern int dw_hdmi_unbind(dw_hdmi*hdmi);

extern int dw_hdmi_phy_i2c_set_addr(dw_hdmi*hdmi,uint8_t address);
extern int dw_hdmi_phy_i2c_write(dw_hdmi*hdmi,uint16_t data,uint8_t address);
extern void dw_hdmi_phy_gen2_pddq(dw_hdmi*hdmi,bool enable);
extern void dw_hdmi_phy_gen2_txpwron(dw_hdmi*hdmi,bool enable);
extern void dw_hdmi_phy_gen2_reset(dw_hdmi*hdmi);

#endif

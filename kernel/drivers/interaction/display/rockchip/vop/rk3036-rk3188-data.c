/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"rockchip-vop.h"

#define REG(_offset,_mask,_shift) {(_offset),(_mask),(_shift),false}

static const rockchip_vop_window rk3036_windows[]={
	{
		.enable=REG(0x00,0x1,0),
		.format=REG(0x00,0x7,3),
		.rb_swap=REG(0x00,0x1,15),
		.act_info=REG(0x34,0x1fff1fff,0),
		.dsp_info=REG(0x38,0x0fff0fff,0),
		.dsp_st=REG(0x3c,0x1fff1fff,0),
		.yrgb_mst=REG(0x20,UINT32_MAX,0),
		.yrgb_vir=REG(0x30,0xffff,0),
		.scale_yrgb=REG(0x40,UINT32_MAX,0),
	},
	{
		.enable=REG(0x00,0x1,1),
		.format=REG(0x00,0x7,6),
		.rb_swap=REG(0x00,0x1,19),
		.act_info=REG(0xb4,0x1fff1fff,0),
		.dsp_info=REG(0xb8,0x0fff0fff,0),
		.dsp_st=REG(0xbc,0x1fff1fff,0),
		.yrgb_mst=REG(0xa0,UINT32_MAX,0),
		.yrgb_vir=REG(0x28,0xffff,0),
		.scale_yrgb=REG(0xc0,UINT32_MAX,0),
	},
};

static const rockchip_vop_window rk3126_windows[]={
	{
		.enable=REG(0x00,0x1,0),
		.format=REG(0x00,0x7,3),
		.rb_swap=REG(0x00,0x1,15),
		.act_info=REG(0x34,0x1fff1fff,0),
		.dsp_info=REG(0x38,0x0fff0fff,0),
		.dsp_st=REG(0x3c,0x1fff1fff,0),
		.yrgb_mst=REG(0x20,UINT32_MAX,0),
		.yrgb_vir=REG(0x30,0xffff,0),
		.scale_yrgb=REG(0x40,UINT32_MAX,0),
	},
	{
		.enable=REG(0x00,0x1,1),
		.format=REG(0x00,0x7,6),
		.rb_swap=REG(0x00,0x1,19),
		.dsp_info=REG(0x50,0x0fff0fff,0),
		.dsp_st=REG(0x54,0x1fff1fff,0),
		.yrgb_mst=REG(0x4c,UINT32_MAX,0),
		.yrgb_vir=REG(0x28,0xffff,0),
	},
};

static const rockchip_vop_window rk3066_windows[]={
	{
		.enable=REG(0x04,0x1,0),
		.format=REG(0x04,0x7,4),
		.rb_swap=REG(0x04,0x1,19),
		.act_info=REG(0x3c,0x1fff1fff,0),
		.dsp_info=REG(0x40,0x0fff0fff,0),
		.dsp_st=REG(0x44,0x1fff1fff,0),
		.yrgb_mst=REG(0x28,UINT32_MAX,0),
		.yrgb_vir=REG(0x38,0xffff,0),
		.scale_yrgb=REG(0x48,UINT32_MAX,0),
	},
	{
		.enable=REG(0x04,0x1,1),
		.format=REG(0x04,0x7,7),
		.rb_swap=REG(0x04,0x1,23),
		.act_info=REG(0x60,0x1fff1fff,0),
		.dsp_info=REG(0x64,0x0fff0fff,0),
		.dsp_st=REG(0x68,0x1fff1fff,0),
		.yrgb_mst=REG(0x54,UINT32_MAX,0),
		.yrgb_vir=REG(0x5c,0xffff,0),
		.scale_yrgb=REG(0x6c,UINT32_MAX,0),
	},
	{
		.enable=REG(0x04,0x1,2),
		.format=REG(0x04,0x7,10),
		.rb_swap=REG(0x04,0x1,27),
		.dsp_info=REG(0x80,0x0fff0fff,0),
		.dsp_st=REG(0x84,0x1fff1fff,0),
		.yrgb_mst=REG(0x78,UINT32_MAX,0),
		.yrgb_vir=REG(0x7c,0xffff,0),
	},
};

static const rockchip_vop_window rk3188_windows[]={
	{
		.enable=REG(0x00,0x1,0),
		.format=REG(0x00,0x7,3),
		.rb_swap=REG(0x00,0x1,15),
		.act_info=REG(0x34,0x1fff1fff,0),
		.dsp_info=REG(0x38,0x0fff0fff,0),
		.dsp_st=REG(0x3c,0x1fff1fff,0),
		.yrgb_mst=REG(0x20,UINT32_MAX,0),
		.yrgb_vir=REG(0x30,0x1fff,0),
		.scale_yrgb=REG(0x40,UINT32_MAX,0),
	},
	{
		.enable=REG(0x00,0x1,1),
		.format=REG(0x00,0x7,6),
		.rb_swap=REG(0x00,0x1,19),
		.dsp_info=REG(0x50,0x07ff07ff,0),
		.dsp_st=REG(0x54,0x0fff0fff,0),
		.yrgb_mst=REG(0x4c,UINT32_MAX,0),
		.yrgb_vir=REG(0x30,0x1fff,16),
	},
};

#define EARLY_TIMING \
	.htotal_pw=REG(0x6c,0x1fff1fff,0), \
	.hact_st_end=REG(0x70,0x1fff1fff,0), \
	.vtotal_pw=REG(0x74,0x1fff1fff,0), \
	.vact_st_end=REG(0x78,0x1fff1fff,0)

#define EARLY_IRQ \
	.irq={ \
		.status=REG(0x10,0xf,0), \
		.enable=REG(0x10,0xf,4), \
		.clear=REG(0x10,0xf,8), \
		.frame_start=BIT(1), \
		.dsp_hold=BIT(0), \
	}

const rockchip_vop_variant rk3036_vop_variant={
	.name="RK3036",
	.version_offset=0x94,
	.max_width=1920,
	.max_height=1080,
	.resource_length=0xc4,
	.windows=ARRAY_SIZE(rk3036_windows),
	.window_data=rk3036_windows,
	.cfg_done=REG(0x90,0x1,0),
	.standby=REG(0x00,0x1,30),
	.out_mode=REG(0x04,0xf,0),
	EARLY_TIMING,
	EARLY_IRQ,
};

const rockchip_vop_variant rk3126_vop_variant={
	.name="RK3126",
	.version_offset=0x94,
	.max_width=1920,
	.max_height=1080,
	.resource_length=0x94,
	.windows=ARRAY_SIZE(rk3126_windows),
	.window_data=rk3126_windows,
	.cfg_done=REG(0x90,0x1,0),
	.standby=REG(0x00,0x1,30),
	.out_mode=REG(0x04,0xf,0),
	.output_enable={
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x2c,0x1,22),
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x2c,0x1,28),
	},
	.output_pin_pol={
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x0c,0x7,4),
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x04,0xf,4),
	},
	.output_dclk_pol={
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x2c,0x1,23),
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x2c,0x1,29),
	},
	EARLY_TIMING,
	EARLY_IRQ,
};

const rockchip_vop_variant rk3066_vop_variant={
	.name="RK3066",
	.version=0x0201,
	.max_width=1920,
	.max_height=1080,
	.resource_length=0xc4,
	.windows=ARRAY_SIZE(rk3066_windows),
	.window_data=rk3066_windows,
	.cfg_done=REG(0xc0,0x1,0),
	.standby=REG(0x00,0x1,1),
	.out_mode=REG(0x08,0xf,0),
	.htotal_pw=REG(0x9c,0x1fff1fff,0),
	.hact_st_end=REG(0xa0,0x1fff1fff,0),
	.vtotal_pw=REG(0xa4,0x1fff1fff,0),
	.vact_st_end=REG(0xa8,0x1fff1fff,0),
	EARLY_IRQ,
};

const rockchip_vop_variant rk3188_vop_variant={
	.name="RK3188",
	.max_width=2048,
	.max_height=1536,
	.resource_length=0x94,
	.windows=ARRAY_SIZE(rk3188_windows),
	.window_data=rk3188_windows,
	.cfg_done=REG(0x90,0x1,0),
	.standby=REG(0x00,0x1,30),
	.out_mode=REG(0x04,0xf,0),
	.htotal_pw=REG(0x6c,0x0fff0fff,0),
	.hact_st_end=REG(0x70,0x0fff0fff,0),
	.vtotal_pw=REG(0x74,0x0fff0fff,0),
	.vact_st_end=REG(0x78,0x0fff0fff,0),
	EARLY_IRQ,
};

#undef EARLY_IRQ
#undef EARLY_TIMING
#undef REG

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"rockchip-vop.h"

#define REG(_offset,_mask,_shift) {(_offset),(_mask),(_shift),false}
#define REG_WM(_offset,_mask,_shift) {(_offset),(_mask),(_shift),true}

static const rockchip_vop_window px30_big_windows[]={
	{
		.enable=REG(0x50,0x1,0),
		.format=REG(0x50,0x7,1),
		.rb_swap=REG(0x50,0x1,12),
		.act_info=REG(0x68,UINT32_MAX,0),
		.dsp_info=REG(0x6c,UINT32_MAX,0),
		.dsp_st=REG(0x70,UINT32_MAX,0),
		.yrgb_mst=REG(0x60,UINT32_MAX,0),
		.yrgb_vir=REG(0x5c,0x1fff,0),
		.scale_yrgb=REG(0x74,UINT32_MAX,0),
	},
	{
		.enable=REG(0x90,0x1,0),
		.format=REG(0x90,0x7,4),
		.rb_swap=REG(0x90,0x1,12),
		.dsp_info=REG(0xa4,UINT32_MAX,0),
		.dsp_st=REG(0xa8,UINT32_MAX,0),
		.yrgb_mst=REG(0xa0,UINT32_MAX,0),
		.yrgb_vir=REG(0x98,0x1fff,0),
	},
	{
		.enable=REG(0x190,0x1,0),
		.gate=REG(0x190,0x1,4),
		.format=REG(0x190,0x3,5),
		.rb_swap=REG(0x190,0x1,20),
		.dsp_info=REG(0x1a4,0x0fff0fff,0),
		.dsp_st=REG(0x1a8,0x1fff1fff,0),
		.yrgb_mst=REG(0x1a0,UINT32_MAX,0),
		.yrgb_vir=REG(0x198,0x1fff,0),
	},
};

static const rockchip_vop_window px30_lit_windows[]={
	{
		.enable=REG(0x90,0x1,0),
		.format=REG(0x90,0x7,4),
		.rb_swap=REG(0x90,0x1,12),
		.dsp_info=REG(0xa4,UINT32_MAX,0),
		.dsp_st=REG(0xa8,UINT32_MAX,0),
		.yrgb_mst=REG(0xa0,UINT32_MAX,0),
		.yrgb_vir=REG(0x98,0x1fff,0),
	},
};

static const rockchip_vop_window rk3506_windows[]={
	{
		.enable=REG(0x90,0x1,0),
		.format=REG(0x90,0x7,4),
		.rb_swap=REG(0x90,0x1,12),
		.dsp_info=REG(0xa4,UINT32_MAX,0),
		.dsp_st=REG(0xa8,UINT32_MAX,0),
		.yrgb_mst=REG(0xa0,UINT32_MAX,0),
		.yrgb_vir=REG(0x98,0x1fff,0),
		.channel=REG(0x94,0xf,8),
	},
};

static const rockchip_vop_window rv1126_windows[]={
	{
		.enable=REG(0x50,0x1,0),
		.format=REG(0x50,0x7,1),
		.rb_swap=REG(0x50,0x1,12),
		.act_info=REG(0x68,UINT32_MAX,0),
		.dsp_info=REG(0x6c,UINT32_MAX,0),
		.dsp_st=REG(0x70,UINT32_MAX,0),
		.yrgb_mst=REG(0x60,UINT32_MAX,0),
		.yrgb_vir=REG(0x5c,0x1fff,0),
		.scale_yrgb=REG(0x74,UINT32_MAX,0),
	},
	{
		.enable=REG(0x190,0x1,0),
		.gate=REG(0x190,0x1,4),
		.format=REG(0x190,0x3,5),
		.rb_swap=REG(0x190,0x1,20),
		.dsp_info=REG(0x1a4,0x0fff0fff,0),
		.dsp_st=REG(0x1a8,0x1fff1fff,0),
		.yrgb_mst=REG(0x1a0,UINT32_MAX,0),
		.yrgb_vir=REG(0x198,0x1fff,0),
	},
};

#define PX30_TIMING \
	.htotal_pw=REG(0x100,0x0fff0fff,0), \
	.hact_st_end=REG(0x104,0x0fff0fff,0), \
	.vtotal_pw=REG(0x108,0x0fff0fff,0), \
	.vact_st_end=REG(0x10c,0x0fff0fff,0)

#define PX30_OUTPUT \
	.output_enable={[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x20,0x1,24)}, \
	.output_pin_pol={[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x20,0x7,26)}, \
	.output_dclk_pol={[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x20,0x1,25)}

#define PX30_IRQ \
	.irq={ \
		.status=REG_WM(0x3c,0xffff,0), \
		.enable=REG_WM(0x34,0xffff,0), \
		.clear=REG_WM(0x38,0xffff,0), \
		.frame_start=BIT(0), \
		.dsp_hold=BIT(8), \
	}

const rockchip_vop_variant px30_vop_big_variant={
	.name="PX30 big",
	.version=0x0206,
	.version_offset=0x04,
	.max_width=1920,
	.max_height=1080,
	.resource_length=0x1ac,
	.windows=ARRAY_SIZE(px30_big_windows),
	.window_data=px30_big_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x18,0x1,1),
	.out_mode=REG(0x28,0xf,16),
	PX30_OUTPUT,
	PX30_TIMING,
	PX30_IRQ,
};

const rockchip_vop_variant px30_vop_lit_variant={
	.name="PX30 lit",
	.version=0x0205,
	.version_offset=0x04,
	.max_width=1920,
	.max_height=1080,
	.resource_length=0x110,
	.windows=ARRAY_SIZE(px30_lit_windows),
	.pipe_id=1,
	.window_data=px30_lit_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x18,0x1,1),
	.out_mode=REG(0x28,0xf,16),
	PX30_OUTPUT,
	PX30_TIMING,
	PX30_IRQ,
};

const rockchip_vop_variant rk3506_vop_variant={
	.name="RK3506",
	.version=0x020e,
	.version_offset=0x04,
	.max_width=1280,
	.max_height=1280,
	.resource_length=0x110,
	.windows=ARRAY_SIZE(rk3506_windows),
	.window_data=rk3506_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x18,0x1,1),
	.out_mode=REG(0x28,0xf,16),
	PX30_OUTPUT,
	PX30_TIMING,
	PX30_IRQ,
};

const rockchip_vop_variant rv1126_vop_variant={
	.name="RV1126",
	.version=0x020b,
	.version_offset=0x04,
	.max_width=1920,
	.max_height=1080,
	.resource_length=0x1ac,
	.windows=ARRAY_SIZE(rv1126_windows),
	.window_data=rv1126_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x18,0x1,1),
	.global_regdone=REG(0x18,0x1,13),
	.out_mode=REG(0x28,0xf,16),
	PX30_OUTPUT,
	PX30_TIMING,
	PX30_IRQ,
};

#undef PX30_IRQ
#undef PX30_OUTPUT
#undef PX30_TIMING
#undef REG_WM
#undef REG

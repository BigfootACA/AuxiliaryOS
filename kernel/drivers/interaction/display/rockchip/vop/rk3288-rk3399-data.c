/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"rockchip-vop.h"

#define REG(_offset,_mask,_shift) {(_offset),(_mask),(_shift),false}
#define REG_WM(_offset,_mask,_shift) {(_offset),(_mask),(_shift),true}

#define FULL_WINDOW(_base) { \
	.base=(_base), \
	.enable=REG(0x30,0x1,0), \
	.format=REG(0x30,0x7,1), \
	.rb_swap=REG(0x30,0x1,12), \
	.act_info=REG(0x48,0x1fff1fff,0), \
	.dsp_info=REG(0x4c,0x0fff0fff,0), \
	.dsp_st=REG(0x50,0x1fff1fff,0), \
	.yrgb_mst=REG(0x40,UINT32_MAX,0), \
	.yrgb_vir=REG(0x3c,0x3fff,0), \
	.scale_yrgb=REG(0x54,UINT32_MAX,0), \
	.channel=REG(0x6c,0xff,0), \
}

#define RK3288_LITE_WINDOW(_base) { \
	.base=(_base), \
	.enable=REG(0xb0,0x1,4), \
	.gate=REG(0xb0,0x1,0), \
	.format=REG(0xb0,0x7,1), \
	.rb_swap=REG(0xb0,0x1,12), \
	.dsp_info=REG(0xc4,0x0fff0fff,0), \
	.dsp_st=REG(0xc8,0x1fff1fff,0), \
	.yrgb_mst=REG(0xc0,UINT32_MAX,0), \
	.yrgb_vir=REG(0xb8,0x1fff,0), \
}

#define RK3368_LITE_WINDOW(_base) { \
	.base=(_base), \
	.enable=REG(0xb0,0x1,4), \
	.gate=REG(0xb0,0x1,0), \
	.format=REG(0xb0,0x3,5), \
	.rb_swap=REG(0xb0,0x1,20), \
	.dsp_info=REG(0xc4,0x0fff0fff,0), \
	.dsp_st=REG(0xc8,0x1fff1fff,0), \
	.yrgb_mst=REG(0xc0,UINT32_MAX,0), \
	.yrgb_vir=REG(0xb8,0x1fff,0), \
}

static const rockchip_vop_window rk3288_windows[]={
	FULL_WINDOW(0x00),
	FULL_WINDOW(0x40),
	RK3288_LITE_WINDOW(0x00),
	RK3288_LITE_WINDOW(0x50),
};

static const rockchip_vop_window rk3368_windows[]={
	FULL_WINDOW(0x00),
	FULL_WINDOW(0x40),
	RK3368_LITE_WINDOW(0x00),
	RK3368_LITE_WINDOW(0x50),
};

static const rockchip_vop_window rk3399_lit_windows[]={
	FULL_WINDOW(0x00),
	RK3368_LITE_WINDOW(0x00),
};

static const rockchip_vop_window rk3228_windows[]={
	FULL_WINDOW(0x00),
	FULL_WINDOW(0x40),
};

static const rockchip_vop_window rk3328_windows[]={
	FULL_WINDOW(0x0d0),
	FULL_WINDOW(0x1d0),
	FULL_WINDOW(0x2d0),
};

#define VOP3_TIMING \
	.htotal_pw=REG(0x188,0x1fff1fff,0), \
	.hact_st_end=REG(0x18c,0x1fff1fff,0), \
	.hpost_st_end=REG(0x170,0x1fff1fff,0), \
	.vtotal_pw=REG(0x190,0x1fff1fff,0), \
	.vact_st_end=REG(0x194,0x1fff1fff,0), \
	.vpost_st_end=REG(0x174,0x1fff1fff,0)

#define RK3368_OUTPUT \
	.output_enable={ \
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x08,0x1,13), \
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x08,0x1,14), \
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x08,0x1,15), \
	}, \
	.output_pin_pol={ \
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x14,0x7,20), \
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x14,0x7,24), \
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x14,0x7,28), \
	}, \
	.output_dclk_pol={ \
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x14,0x1,23), \
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x14,0x1,27), \
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x14,0x1,31), \
	}

#define RK3399_OUTPUT \
	.output_enable={ \
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x08,0x1,13), \
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x08,0x1,14), \
		[ROCKCHIP_DISPLAY_OUTPUT_DP]=REG(0x08,0x1,11), \
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x08,0x1,15), \
	}, \
	.output_pin_pol={ \
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x14,0x7,20), \
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x14,0x7,24), \
		[ROCKCHIP_DISPLAY_OUTPUT_DP]=REG(0x14,0x7,16), \
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x14,0x7,28), \
	}, \
	.output_dclk_pol={ \
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x14,0x1,23), \
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x14,0x1,27), \
		[ROCKCHIP_DISPLAY_OUTPUT_DP]=REG(0x14,0x1,19), \
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x14,0x1,31), \
	}

#define RK3288_IRQ \
	.irq={ \
		.status=REG(0x20,0xf,0), \
		.enable=REG(0x20,0xf,4), \
		.clear=REG(0x20,0xf,8), \
		.frame_start=BIT(1), \
		.dsp_hold=BIT(0), \
	}

#define RK3368_IRQ \
	.irq={ \
		.status=REG_WM(0x2c,0x3fff,0), \
		.enable=REG_WM(0x24,0x3fff,0), \
		.clear=REG_WM(0x28,0x3fff,0), \
		.frame_start=BIT(0), \
		.dsp_hold=BIT(13), \
	}

#define RK3366_IRQ \
	.irq={ \
		.status=REG_WM(0x288,0xffff,0), \
		.enable=REG_WM(0x280,0xffff,0), \
		.clear=REG_WM(0x284,0xffff,0), \
		.frame_start=BIT(0), \
		.dsp_hold=BIT(13), \
	}

const rockchip_vop_variant rk3288_vop_variant={
	.name="RK3288",
	.version=0x0301,
	.version_offset=0x04,
	.max_width=3840,
	.max_height=2160,
	.resource_length=0x198,
	.windows=ARRAY_SIZE(rk3288_windows),
	.pipe_id=UINT8_MAX,
	.rgb10=true,
	.window_data=rk3288_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x08,0x1,22),
	.out_mode=REG(0x10,0xf,0),
	.output_enable={
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x08,0x1,13),
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x08,0x1,14),
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x08,0x1,15),
	},
	.output_pin_pol={
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x10,0xf,4),
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x10,0xf,4),
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x10,0xf,4),
	},
	VOP3_TIMING,
	RK3288_IRQ,
};

const rockchip_vop_variant rk3368_vop_variant={
	.name="RK3368",
	.version=0x0302,
	.version_offset=0x04,
	.max_width=4096,
	.max_height=2160,
	.resource_length=0x198,
	.windows=ARRAY_SIZE(rk3368_windows),
	.window_data=rk3368_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x08,0x1,22),
	.global_regdone=REG(0x08,0x1,11),
	.out_mode=REG(0x10,0xf,0),
	RK3368_OUTPUT,
	VOP3_TIMING,
	RK3368_IRQ,
};

const rockchip_vop_variant rk3366_vop_variant={
	.name="RK3366",
	.version=0x0304,
	.version_offset=0x04,
	.max_width=4096,
	.max_height=2160,
	.resource_length=0x28c,
	.windows=ARRAY_SIZE(rk3368_windows),
	.window_data=rk3368_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x08,0x1,22),
	.global_regdone=REG(0x08,0x1,11),
	.out_mode=REG(0x10,0xf,0),
	RK3368_OUTPUT,
	VOP3_TIMING,
	RK3366_IRQ,
};

const rockchip_vop_variant rk3399_vop_big_variant={
	.name="RK3399 big",
	.version=0x0305,
	.version_offset=0x04,
	.max_width=4096,
	.max_height=2160,
	.resource_length=0x28c,
	.windows=ARRAY_SIZE(rk3368_windows),
	.rgb10=true,
	.window_data=rk3368_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x08,0x1,22),
	.global_regdone=REG(0x08,0x1,11),
	.out_mode=REG(0x10,0xf,0),
	RK3399_OUTPUT,
	VOP3_TIMING,
	RK3366_IRQ,
};

const rockchip_vop_variant rk3399_vop_lit_variant={
	.name="RK3399 lit",
	.version=0x0306,
	.version_offset=0x04,
	.max_width=2560,
	.max_height=1600,
	.resource_length=0x28c,
	.windows=ARRAY_SIZE(rk3399_lit_windows),
	.pipe_id=1,
	.window_data=rk3399_lit_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x08,0x1,22),
	.global_regdone=REG(0x08,0x1,11),
	.out_mode=REG(0x10,0xf,0),
	RK3399_OUTPUT,
	VOP3_TIMING,
	RK3366_IRQ,
};

const rockchip_vop_variant rk3228_vop_variant={
	.name="RK3228",
	.version=0x0307,
	.version_offset=0x04,
	.max_width=4096,
	.max_height=2160,
	.resource_length=0x28c,
	.windows=ARRAY_SIZE(rk3228_windows),
	.rgb10=true,
	.window_data=rk3228_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x08,0x1,22),
	.global_regdone=REG(0x08,0x1,11),
	.out_mode=REG(0x10,0xf,0),
	RK3399_OUTPUT,
	VOP3_TIMING,
	RK3366_IRQ,
};

const rockchip_vop_variant rk3328_vop_variant={
	.name="RK3328",
	.version=0x0308,
	.version_offset=0x04,
	.max_width=4096,
	.max_height=2160,
	.resource_length=0x628,
	.windows=ARRAY_SIZE(rk3328_windows),
	.rgb10=true,
	.window_data=rk3328_windows,
	.cfg_done=REG(0x00,0x1,0),
	.standby=REG(0x08,0x1,22),
	.global_regdone=REG(0x08,0x1,11),
	.out_mode=REG(0x10,0xf,0),
	.output_enable={
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x08,0x1,13),
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x08,0x1,14),
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x08,0x1,15),
	},
	.output_pin_pol={
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x14,0x7,20),
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x14,0x7,24),
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x14,0x7,28),
	},
	.output_dclk_pol={
		[ROCKCHIP_DISPLAY_OUTPUT_HDMI]=REG(0x14,0x1,23),
		[ROCKCHIP_DISPLAY_OUTPUT_EDP]=REG(0x14,0x1,27),
		[ROCKCHIP_DISPLAY_OUTPUT_DSI]=REG(0x14,0x1,31),
	},
	.htotal_pw=REG(0x618,0x1fff1fff,0),
	.hact_st_end=REG(0x61c,0x1fff1fff,0),
	.hpost_st_end=REG(0x600,0x1fff1fff,0),
	.vtotal_pw=REG(0x620,0x1fff1fff,0),
	.vact_st_end=REG(0x624,0x1fff1fff,0),
	.vpost_st_end=REG(0x604,0x1fff1fff,0),
	.irq={
		.status=REG_WM(0xe8,0xffff,0),
		.enable=REG_WM(0xe0,0xffff,0),
		.clear=REG_WM(0xe4,0xffff,0),
		.frame_start=BIT(0),
		.dsp_hold=BIT(13),
	},
};

#undef RK3366_IRQ
#undef RK3368_IRQ
#undef RK3288_IRQ
#undef RK3399_OUTPUT
#undef RK3368_OUTPUT
#undef VOP3_TIMING
#undef RK3368_LITE_WINDOW
#undef RK3288_LITE_WINDOW
#undef FULL_WINDOW
#undef REG_WM
#undef REG

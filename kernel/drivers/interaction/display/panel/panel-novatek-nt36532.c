/* SPDX-License-Identifier: GPL-2.0-only */
/* Novatek NT36532 dual-DSI DSC panel, adapted from Linux mainline. */

#define TAG "panel-novatek-nt36532"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/connections/gpio.h>
#include<kernel/power/regulator.h>

#include "nt36532-private.h"

typedef struct nt36532_mode{
	display_timing timing;
	uint8_t fps_b2;
	uint8_t fps_b3;
}nt36532_mode;

static int nt36532_write_both(nt36532*ctx,const uint8_t*data,size_t length){
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->dsi);i++)
		if((r=display_mipi_dsi_dcs_write_buffer(&ctx->dsi[i],data,length))!=0)
			return r;
	return 0;
}

#define NT36532_CMD(_ctx,...) ({ \
	const uint8_t _data[]={__VA_ARGS__}; \
	nt36532_write_both((_ctx),_data,ARRAY_SIZE(_data)); \
})

static int nt36532_select_page(nt36532*ctx,uint8_t page){
	int r;
	if((r=NT36532_CMD(ctx,0xff,page))!=0)return r;
	return NT36532_CMD(ctx,0xfb,0x01);
}

static int nt36532_init_cabc(nt36532*ctx){
	int r;
	if((r=nt36532_select_page(ctx,0x23))!=0)return r;
	if((r=NT36532_CMD(ctx,0x00,0x80))!=0)return r;
	if((r=NT36532_CMD(ctx,0x01,0x84))!=0)return r;
	if((r=NT36532_CMD(ctx,0x05,0x2d))!=0)return r;
	if((r=NT36532_CMD(ctx,0x06,0x00))!=0)return r;
	if((r=NT36532_CMD(ctx,0x11,0x04))!=0)return r;
	if((r=NT36532_CMD(ctx,0x12,0x2c))!=0)return r;
	if((r=NT36532_CMD(ctx,0x15,0x9e))!=0)return r;
	if((r=NT36532_CMD(ctx,0x16,0x16))!=0)return r;
	/* UI gamma table. */
	static const uint8_t ui[][2]={
		{0x29,0x0a},{0x30,0xff},{0x31,0xfe},{0x32,0xfd},
		{0x33,0xfb},{0x34,0xf8},{0x35,0xf5},{0x36,0xf3},
		{0x37,0xf2},{0x38,0xf2},{0x39,0xf2},{0x3a,0xef},
		{0x3b,0xec},{0x3d,0xe9},{0x3f,0xe5},{0x40,0xe5},{0x41,0xe5},
	};
	/* Still-image gamma table. */
	static const uint8_t still[][2]={
		{0x2a,0x13},{0x45,0xff},{0x46,0xf4},{0x47,0xe7},
		{0x48,0xda},{0x49,0xcd},{0x4a,0xc0},{0x4b,0xb3},
		{0x4c,0xb1},{0x4d,0xb1},{0x4e,0xb1},{0x4f,0x95},
		{0x50,0x79},{0x51,0x5c},{0x52,0x58},{0x53,0x58},{0x54,0x58},
	};
	/* Moving-image gamma table. */
	static const uint8_t video[][2]={
		{0x2b,0x0e},{0x58,0xff},{0x59,0xfb},{0x5a,0xf7},
		{0x5b,0xf3},{0x5c,0xef},{0x5d,0xe3},{0x5e,0xd8},
		{0x5f,0xd6},{0x60,0xd6},{0x61,0xd6},{0x62,0xc8},
		{0x63,0xb7},{0x64,0xaa},{0x65,0xa8},{0x66,0xa8},{0x67,0xa8},
	};
	for(unsigned i=0;i<ARRAY_SIZE(ui);i++)
		if((r=nt36532_write_both(ctx,ui[i],sizeof(ui[i])))!=0)return r;
	for(unsigned i=0;i<ARRAY_SIZE(still);i++)
		if((r=nt36532_write_both(ctx,still[i],sizeof(still[i])))!=0)return r;
	for(unsigned i=0;i<ARRAY_SIZE(video);i++)
		if((r=nt36532_write_both(ctx,video[i],sizeof(video[i])))!=0)return r;
	if((r=nt36532_select_page(ctx,0x10))!=0)return r;
	if((r=NT36532_CMD(ctx,0x51,0x0f,0xff))!=0)return r;
	return NT36532_CMD(ctx,0x53,0x24);
}

static int nt36532_boe_vendor_init(nt36532*ctx){
	int r;
	if((r=nt36532_select_page(ctx,0x2a))!=0)return r;
	if((r=NT36532_CMD(ctx,0xc4,0x82))!=0)return r;
	if((r=nt36532_select_page(ctx,0x26))!=0)return r;
	if((r=NT36532_CMD(ctx,0x3b,0x06))!=0)return r;
	if((r=NT36532_CMD(ctx,0x4b,0x06))!=0)return r;
	if((r=nt36532_select_page(ctx,0x22))!=0)return r;
	return NT36532_CMD(ctx,0xc4,0x06);
}

static int nt36532_csot_vendor_init(nt36532*ctx){
	int r=nt36532_select_page(ctx,0x2a);
	if(r)return r;
	return NT36532_CMD(ctx,0xbc,0x77,0x07);
}

#define NT36532_TIMING(_hfp,_vfp,_fps,_id,_flags) { \
	.id=(_id), \
	.clock_khz=(3200U+(_hfp)+32U+32U)*(2136U+(_vfp)+2U+104U)*(_fps)/1000U, \
	.hdisplay=3200U, \
	.hsync_start=3200U+(_hfp), \
	.hsync_end=3200U+(_hfp)+32U, \
	.htotal=3200U+(_hfp)+64U, \
	.vdisplay=2136U, \
	.vsync_start=2136U+(_vfp), \
	.vsync_end=2136U+(_vfp)+2U, \
	.vtotal=2136U+(_vfp)+106U, \
	.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC|(_flags), \
}

static const nt36532_mode nt36532_modes[]={
	{NT36532_TIMING(234U,68U,120U,0,DISPLAY_TIMING_PREFERRED),0x91,0x40},
	{NT36532_TIMING(42U,68U,144U,1,0),0x00,0x00},
	{NT36532_TIMING(618U,68U,90U,2,0),0x00,0x80},
	{NT36532_TIMING(234U,2378U,60U,3,0),0x91,0x40},
};

static bool nt36532_timing_equal(const display_timing*a,const display_timing*b){
	return a->clock_khz==b->clock_khz&&a->hdisplay==b->hdisplay&&
		a->hsync_start==b->hsync_start&&a->hsync_end==b->hsync_end&&
		a->htotal==b->htotal&&a->vdisplay==b->vdisplay&&
		a->vsync_start==b->vsync_start&&a->vsync_end==b->vsync_end&&
		a->vtotal==b->vtotal;
}

static const nt36532_mode*nt36532_current_mode(nt36532*ctx){
	if(ctx->panel.timing_valid)for(unsigned i=0;i<ARRAY_SIZE(nt36532_modes);i++)
		if(nt36532_timing_equal(&ctx->panel.timing,&nt36532_modes[i].timing))
			return &nt36532_modes[i];
	return &nt36532_modes[0];
}

static int nt36532_init_sequence(nt36532*ctx){
	const nt36532_mode*mode=nt36532_current_mode(ctx);
	uint8_t b2[]={0xb2,mode->fps_b2};
	uint8_t b3[]={0xb3,mode->fps_b3};
	int r;
	if((r=nt36532_select_page(ctx,0x27))!=0)return r;
	if((r=NT36532_CMD(ctx,0xd0,0x31))!=0)return r;
	if((r=NT36532_CMD(ctx,0xd1,ctx->desc->esd_threshold))!=0)return r;
	if((r=NT36532_CMD(ctx,0xd2,0x38))!=0)return r;
	if((r=NT36532_CMD(ctx,0xde,0x43))!=0)return r;
	if((r=NT36532_CMD(ctx,0xdf,0x02))!=0)return r;
	if((r=nt36532_init_cabc(ctx))!=0)return r;
	if((r=nt36532_select_page(ctx,0x25))!=0)return r;
	if((r=NT36532_CMD(ctx,0x0f,0x20))!=0)return r;
	if((r=nt36532_select_page(ctx,0x27))!=0)return r;
	if((r=NT36532_CMD(ctx,0x13,0x00))!=0)return r;
	if((r=NT36532_CMD(ctx,0x14,0x11))!=0)return r;
	if((r=ctx->desc->vendor_init(ctx))!=0)return r;
	if((r=nt36532_select_page(ctx,0xf0))!=0)return r;
	if((r=NT36532_CMD(ctx,0xfa,0x05))!=0)return r;
	if((r=NT36532_CMD(ctx,0x76,0x16))!=0)return r;
	if((r=nt36532_select_page(ctx,0x10))!=0)return r;
	if((r=NT36532_CMD(ctx,0x3b,0x03,0x6a,0x44,0x04,0x04,0x00))!=0)return r;
	if((r=NT36532_CMD(ctx,0x90,0x03))!=0)return r;
	r=NT36532_CMD(
		ctx,0x91,0xab,0xa8,0x00,0x18,0xd2,0x00,0x00,0x00,
		0x02,0x9f,0x00,0x0b,0x04,0x86,0x02,0xdc
	);
	if(r)return r;
	if((r=NT36532_CMD(ctx,0x92,0x10,0xf0))!=0)return r;
	if((r=NT36532_CMD(ctx,0x9d,0x01))!=0)return r;
	if(ctx->desc->framerate_regs_swapped){
		if((r=nt36532_write_both(ctx,b2,sizeof(b2)))!=0)return r;
		return nt36532_write_both(ctx,b3,sizeof(b3));
	}
	if((r=nt36532_write_both(ctx,b3,sizeof(b3)))!=0)return r;
	return nt36532_write_both(ctx,b2,sizeof(b2));
}

static int nt36532_reset(nt36532*ctx){
	int r;
	/* Logical high asserts the active-low reset line. */
	if((r=gpiod_direction_output(ctx->reset_gpio,true))!=0)return r;
	msleep(10);
	if((r=gpiod_set_value(ctx->reset_gpio,false))!=0)return r;
	usleep(3000);
	if((r=gpiod_set_value(ctx->reset_gpio,true))!=0)return r;
	usleep(3000);
	if((r=gpiod_set_value(ctx->reset_gpio,false))!=0)return r;
	msleep(15);
	return 0;
}

static int nt36532_power_down(nt36532 *ctx)
{
	int r;

	if (!ctx->vddi_enabled)
		return 0;
	r = gpiod_set_value(ctx->reset_gpio, true);
	if (r)
		return r;
	r = regulator_disable(ctx->vddi);
	if (!r)
		ctx->vddi_enabled = false;
	return r;
}

static int nt36532_prepare(display_panel *panel)
{
	nt36532 *ctx = panel ? panel->private : NULL;
	int r, cleanup;

	if (unlikely(!ctx))
		return EINVAL;
	if (ctx->vddi_enabled)
		return EBUSY;
	r = regulator_enable(ctx->vddi);
	if (r)
		return r;
	ctx->vddi_enabled = true;
	r = nt36532_reset(ctx);
	if (!r)
		r = nt36532_init_sequence(ctx);
	if (!r)
		r = NT36532_CMD(ctx, MIPI_DCS_EXIT_SLEEP_MODE);
	if (!r) {
		msleep(120);
		return 0;
	}
	cleanup = nt36532_power_down(ctx);
	return cleanup ? cleanup : r;
}

/* The firmware left the panel out of sleep and displaying: hold its supply and keep it out of reset. */
static int nt36532_adopt(display_panel *panel)
{
	nt36532 *ctx = panel ? panel->private : NULL;
	int r;

	if (unlikely(!ctx))
		return EINVAL;
	if (ctx->vddi_enabled)
		return EBUSY;
	r = gpiod_direction_output(ctx->reset_gpio, false);
	if (r)
		return r;
	r = regulator_enable(ctx->vddi);
	if (!r)
		ctx->vddi_enabled = true;
	return r;
}

static int nt36532_enable(display_panel*panel){
	nt36532*ctx=panel?panel->private:NULL;
	int r;
	if(unlikely(!ctx))return EINVAL;
	if((r=NT36532_CMD(ctx,MIPI_DCS_SET_DISPLAY_ON))!=0)return r;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->dsi);i++)
		if((r=display_mipi_dsi_picture_parameter_set(&ctx->dsi[i],ctx->pps))!=0)
			return r;
	return 0;
}

static int nt36532_disable(display_panel*panel){
	nt36532*ctx=panel?panel->private:NULL;
	int r;
	if(unlikely(!ctx))return EINVAL;
	r=NT36532_CMD(ctx,MIPI_DCS_SET_DISPLAY_OFF);
	msleep(20);
	return r;
}

static int nt36532_unprepare(display_panel *panel)
{
	nt36532 *ctx = panel ? panel->private : NULL;

	if (unlikely(!ctx))
		return EINVAL;
	if (!ctx->vddi_enabled)
		return 0;
	/* Reset and power removal complete teardown even if sleep is rejected. */
	(void)NT36532_CMD(ctx, MIPI_DCS_ENTER_SLEEP_MODE);
	msleep(100);
	return nt36532_power_down(ctx);
}

static int nt36532_get_modes(display_panel*panel,display_timing*timings,size_t capacity){
	(void)panel;
	if(unlikely(!timings||!capacity))return EINVAL;
	capacity=MIN(capacity,ARRAY_SIZE(nt36532_modes));
	for(size_t i=0;i<capacity;i++)timings[i]=nt36532_modes[i].timing;
	return (int)capacity;
}

const display_panel_ops nt36532_panel_ops = {
	.prepare=nt36532_prepare,
	.enable=nt36532_enable,
	.disable=nt36532_disable,
	.unprepare=nt36532_unprepare,
	.get_modes=nt36532_get_modes,
	.adopt = nt36532_adopt,
};

const nt36532_desc nt36532_boe_desc = {
	.name="BOE",
	.esd_threshold=0x20,
	.vendor_init=nt36532_boe_vendor_init,
};

static const nt36532_desc nt36532_csot_desc={
	.name="CSOT",
	.esd_threshold=0,
	.vendor_init=nt36532_csot_vendor_init,
	.framerate_regs_swapped=true,
};

static int nt36532_detect_source(nt36532*ctx){
	gpio_desc*id;
	int r,value;
	errno=0;
	id=gpiod_get_optional(ctx->dev,"lcd-id",0);
	if(!id)return errno==ENODEV||errno==ENOENT?0:errno?:EPROBE_DEFER;
	r=gpiod_direction_input(id);
	if(!r)value=gpiod_get_value(id);
	if(!r&&(value==0||value==1)){
		const nt36532_desc*detected=value?&nt36532_boe_desc:&nt36532_csot_desc;
		if(ctx->desc!=detected){
			ctx->desc=detected;
			dev_info(ctx->dev,"lcd-id strap selects %s",detected->name);
		}
	}else if(!r)r=value?:EIO;
	gpiod_put(id);
	return r;
}

static int nt36532_setup_dsc(nt36532*ctx){
	static const uint16_t thresholds[]={
		896,1792,2688,3584,4480,5376,6272,6720,7168,7616,
		7744,7872,8000,8064,
	};
	static const int8_t range[][3]={
		{0,8,2},{4,8,0},{5,9,0},{5,10,-2},{7,11,-4},
		{7,11,-6},{7,11,-8},{7,12,-8},{7,13,-8},{7,14,-10},
		{9,15,-10},{9,16,-12},{9,17,-12},{11,17,-12},{17,19,-12},
	};
	display_dsc_config*c=&ctx->dsc;
	*c=(display_dsc_config){
		.dsc_version_major=1,
		.dsc_version_minor=1,
		.line_buf_depth=11,
		.bits_per_component=10,
		.slice_count=2,
		.slice_width=800,
		.slice_height=24,
		.pic_width=3200,
		.pic_height=2136,
		.bits_per_pixel=8U<<4,
		.convert_rgb=true,
		.block_pred_enable=true,
		.rc_tgt_offset_high=3,
		.rc_tgt_offset_low=3,
		.rc_edge_factor=6,
		.rc_quant_incr_limit0=15,
		.rc_quant_incr_limit1=15,
		.initial_xmit_delay=512,
		.first_line_bpg_offset=13,
		.initial_offset=6144,
		.rc_model_size=8192,
		.flatness_min_qp=7,
		.flatness_max_qp=16,
		.initial_scale_value=32,
		.mux_word_size=48,
	};
	for(unsigned i=0;i<ARRAY_SIZE(thresholds);i++)
		c->rc_buf_thresh[i]=thresholds[i]>>6;
	for(unsigned i=0;i<ARRAY_SIZE(range);i++){
		c->rc_range_params[i]=(display_dsc_rc_range){
			.range_min_qp=(uint8_t)range[i][0],
			.range_max_qp=(uint8_t)range[i][1],
			.range_bpg_offset=(uint8_t)range[i][2]&0x3fU,
		};
	}
	CHKRET(display_dsc_compute_rc_parameters(c));
	return display_dsc_pack_pps(c,ctx->pps);
}

static int nt36532_find_hosts(nt36532*ctx,display_mipi_dsi_host**hosts){
	of_node endpoint,controller;
	if(unlikely(!ctx||!ctx->dev||!ctx->dev->parent))return EINVAL;
	hosts[0]=display_mipi_dsi_host_find(&ctx->dev->parent->of);
	if(!hosts[0])return EPROBE_DEFER;
	if(of_graph_get_endpoint_by_id(&ctx->dev->of,1,0,&endpoint))return ENODEV;
	if(of_graph_get_remote_port_parent(&endpoint,&controller))return ENODEV;
	hosts[1]=display_mipi_dsi_host_find(&controller);
	return hosts[1]?0:EPROBE_DEFER;
}

static int nt36532_release(nt36532*ctx){
	int r;
	if(!ctx)return EINVAL;
	if(ctx->panel.registered){
		if((r=display_panel_unregister(&ctx->panel))!=0)return r;
	}
	r = nt36532_power_down(ctx);
	if (r)
		return r;
	for(unsigned i=ARRAY_SIZE(ctx->dsi);i;i--)
		if(ctx->dsi[i-1U].host)display_mipi_dsi_detach(&ctx->dsi[i-1U]);
	if(ctx->reset_gpio){
		if(ctx->reset_requested)gpiod_free(ctx->reset_gpio);
		gpiod_put(ctx->reset_gpio);
		ctx->reset_gpio=NULL;
		ctx->reset_requested=false;
	}
	if(ctx->vddi){
		regulator_put(ctx->vddi);
		ctx->vddi=NULL;
	}
	return 0;
}

static int nt36532_probe(device*dev){
	nt36532*ctx;
	display_mipi_dsi_host*hosts[2];
	int r;
	if(unlikely(!dev||!(ctx=dev->data)||!dev->of.match))return EINVAL;
	ctx->desc=dev->of.match->data;
	if(unlikely(!ctx->desc))return EINVAL;
	ctx->dev=dev;
	if((r=nt36532_detect_source(ctx))!=0)goto fail;
	if((r=nt36532_setup_dsc(ctx))!=0)goto fail;
	if((r=nt36532_find_hosts(ctx,hosts))!=0)goto fail;
	errno=0;
	ctx->vddi=regulator_get(dev,"vddi");
	if(!ctx->vddi){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	errno=0;
	ctx->reset_gpio=gpiod_get(dev,"reset",0);
	if(!ctx->reset_gpio){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=gpiod_request(ctx->reset_gpio,"nt36532-reset"))!=0)goto fail;
	ctx->reset_requested=true;
	/*
	 * The line stays as the firmware left it: a panel it left displaying
	 * keeps doing so until a prepare resets it or an output takes it over.
	 */
	for(unsigned i=0;i<ARRAY_SIZE(ctx->dsi);i++){
		r=display_mipi_dsi_device_init(
			&ctx->dsi[i],dev,hosts[i],0,4,MIPI_DSI_FMT_RGB101010,
			MIPI_DSI_MODE_VIDEO|MIPI_DSI_MODE_LPM
		);
		if(r)goto fail;
		ctx->dsi[i].dsc=&ctx->dsc;
		if((r=display_mipi_dsi_attach(&ctx->dsi[i]))!=0)goto fail;
	}
	ctx->panel=(display_panel){
		.dev=dev,
		.ops=&nt36532_panel_ops,
		/* Both lcd-id variants share the active area of Linux panel-novatek-nt36532. */
		.width_mm=239,
		.height_mm=159,
		.private=ctx,
	};
	if((r=display_panel_register(&ctx->panel))!=0)goto fail;
	dev_info(
		dev,"Novatek NT36532 %s 3200x2136 dual-DSI DSC panel",
		ctx->desc->name
	);
	return 0;
fail:
	{
		int cleanup=nt36532_release(ctx);
		if(cleanup){
			dev->remove_pending=true;
			return cleanup;
		}
	}
	return r;
}

static int nt36532_remove(device*dev){
	nt36532*ctx=dev?dev->data:NULL;
	int r;
	if(unlikely(!ctx))return EINVAL;
	r = display_panel_disable(&ctx->panel);
	if (r)
		return r;
	r = display_panel_unprepare(&ctx->panel);
	if (r)
		return r;
	return nt36532_release(ctx);
}

/* Deliberately do not match the generic Novatek fallback: an SPI touchscreen
 * on the same TDDI uses that compatible and must remain owned by the SPI bus. */
static const of_match nt36532_of_match[]={
	{"xiaomi,p81-boe",&nt36532_boe_desc},
	{"xiaomi,p81-csot",&nt36532_csot_desc},
	{NULL,NULL},
};

static driver nt36532_driver={
	.id="panel-novatek-nt36532",
	.name="Novatek NT36532 DSI panel",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(nt36532),
	.probe=nt36532_probe,
	.remove=nt36532_remove,
	.of=(of_match*)nt36532_of_match,
};

REGISTER_DRIVER(nt36532_driver);

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Truly NT35597 dual-DSI panel, adapted from Linux mainline. */

#define TAG "panel-truly-nt35597"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/connections/gpio.h>
#include<kernel/power/regulator.h>

typedef struct nt35597_command{
	uint8_t data[4];
	uint8_t length;
}nt35597_command;

typedef struct nt35597_config{
	const display_timing*mode;
	const nt35597_command*commands;
	size_t command_count;
	uint32_t width_mm;
	uint32_t height_mm;
}nt35597_config;

typedef struct truly_nt35597{
	device*dev;
	const nt35597_config*config;
	display_panel panel;
	display_mipi_dsi_device dsi[2];
	regulator*supplies[3];
	gpio_desc*reset_gpio;
	gpio_desc*mode_gpio;
	unsigned supplies_enabled;
	bool reset_requested;
	bool mode_requested;
}truly_nt35597;

static const char*const nt35597_supply_names[]={"vdda","vdispp","vdispn"};
static const int nt35597_enable_loads[]={62000,100000,100000};
static const int nt35597_disable_loads[]={80,100,100};

static const nt35597_command qcom_2k_panel_magic_commands[]={
	{{0xff,0x20},2},{{0xfb,0x01},2},{{0x00,0x01},2},{{0x01,0x55},2},
	{{0x02,0x45},2},{{0x05,0x40},2},{{0x06,0x19},2},{{0x07,0x1e},2},
	{{0x0b,0x73},2},{{0x0c,0x73},2},{{0x0e,0xb0},2},{{0x0f,0xae},2},
	{{0x11,0xb8},2},{{0x13,0x00},2},{{0x58,0x80},2},{{0x59,0x01},2},
	{{0x5a,0x00},2},{{0x5b,0x01},2},{{0x5c,0x80},2},{{0x5d,0x81},2},
	{{0x5e,0x00},2},{{0x5f,0x01},2},{{0x72,0x11},2},{{0x68,0x03},2},
	{{0xff,0x24},2},{{0xfb,0x01},2},{{0x00,0x1c},2},{{0x01,0x0b},2},
	{{0x02,0x0c},2},{{0x03,0x01},2},{{0x04,0x0f},2},{{0x05,0x10},2},
	{{0x06,0x10},2},{{0x07,0x10},2},{{0x08,0x89},2},{{0x09,0x8a},2},
	{{0x0a,0x13},2},{{0x0b,0x13},2},{{0x0c,0x15},2},{{0x0d,0x15},2},
	{{0x0e,0x17},2},{{0x0f,0x17},2},{{0x10,0x1c},2},{{0x11,0x0b},2},
	{{0x12,0x0c},2},{{0x13,0x01},2},{{0x14,0x0f},2},{{0x15,0x10},2},
	{{0x16,0x10},2},{{0x17,0x10},2},{{0x18,0x89},2},{{0x19,0x8a},2},
	{{0x1a,0x13},2},{{0x1b,0x13},2},{{0x1c,0x15},2},{{0x1d,0x15},2},
	{{0x1e,0x17},2},{{0x1f,0x17},2},{{0x20,0x40},2},{{0x21,0x01},2},
	{{0x22,0x00},2},{{0x23,0x40},2},{{0x24,0x40},2},{{0x25,0x6d},2},
	{{0x26,0x40},2},{{0x27,0x40},2},{{0xe0,0x00},2},{{0xdc,0x21},2},
	{{0xdd,0x22},2},{{0xde,0x07},2},{{0xdf,0x07},2},{{0xe3,0x6d},2},
	{{0xe1,0x07},2},{{0xe2,0x07},2},{{0x29,0xd8},2},{{0x2a,0x2a},2},
	{{0x4b,0x03},2},{{0x4c,0x11},2},{{0x4d,0x10},2},{{0x4e,0x01},2},
	{{0x4f,0x01},2},{{0x50,0x10},2},{{0x51,0x00},2},{{0x52,0x80},2},
	{{0x53,0x00},2},{{0x56,0x00},2},{{0x54,0x07},2},{{0x58,0x07},2},
	{{0x55,0x25},2},{{0x5b,0x43},2},{{0x5c,0x00},2},{{0x5f,0x73},2},
	{{0x60,0x73},2},{{0x63,0x22},2},{{0x64,0x00},2},{{0x67,0x08},2},
	{{0x68,0x04},2},{{0x72,0x02},2},{{0x7a,0x80},2},{{0x7b,0x91},2},
	{{0x7c,0xd8},2},{{0x7d,0x60},2},{{0x7f,0x15},2},{{0x75,0x15},2},
	{{0xb3,0xc0},2},{{0xb4,0x00},2},{{0xb5,0x00},2},{{0x78,0x00},2},
	{{0x79,0x00},2},{{0x80,0x00},2},{{0x83,0x00},2},{{0x93,0x0a},2},
	{{0x94,0x0a},2},{{0x8a,0x00},2},{{0x9b,0xff},2},{{0x9d,0xb0},2},
	{{0x9f,0x63},2},{{0x98,0x10},2},{{0xec,0x00},2},{{0xff,0x10},2},
	{{0x3b,0x03,0x0a,0x0a},4},{{0x35,0x00},2},{{0xe5,0x01},2},
	{{0xbb,0x03},2},{{0xfb,0x01},2},
};

static const display_timing qcom_sdm845_mtp_2k_mode={
	.id=0,
	.clock_khz=268316,
	.hdisplay=1440,
	.hsync_start=1640,
	.hsync_end=1672,
	.htotal=1736,
	.vdisplay=2560,
	.vsync_start=2568,
	.vsync_end=2569,
	.vtotal=2576,
	.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC|
		DISPLAY_TIMING_PREFERRED,
};

static const nt35597_config nt35597_sdm845={
	.mode=&qcom_sdm845_mtp_2k_mode,
	.commands=qcom_2k_panel_magic_commands,
	.command_count=ARRAY_SIZE(qcom_2k_panel_magic_commands),
	.width_mm=74,
	.height_mm=131,
};

static int nt35597_write_both(truly_nt35597*ctx,const void*data,size_t length){
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->dsi);i++)
		if((r=display_mipi_dsi_dcs_write_buffer(&ctx->dsi[i],data,length))!=0)
			return r;
	return 0;
}

static int nt35597_command_both(truly_nt35597*ctx,uint8_t command){
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->dsi);i++)
		if((r=display_mipi_dsi_dcs_write(&ctx->dsi[i],command,NULL,0))!=0)
			return r;
	return 0;
}

static int nt35597_power_on(truly_nt35597*ctx){
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->supplies);i++){
		if(!ctx->supplies[i])continue;
		r=regulator_set_load(ctx->supplies[i],nt35597_enable_loads[i]);
		if(r&&r!=ENOTSUP)goto fail;
	}
	for(unsigned i=0;i<ARRAY_SIZE(ctx->supplies);i++){
		if(!ctx->supplies[i])continue;
		if((r=regulator_enable(ctx->supplies[i]))!=0)goto fail;
		ctx->supplies_enabled=i+1U;
	}
	if((r=gpiod_set_value(ctx->reset_gpio,false))!=0)goto fail;
	msleep(10);
	if((r=gpiod_set_value(ctx->reset_gpio,true))!=0)goto fail;
	msleep(10);
	if((r=gpiod_set_value(ctx->reset_gpio,false))!=0)goto fail;
	msleep(10);
	return 0;
fail:
	(void)gpiod_set_value(ctx->reset_gpio,true);
	for(unsigned i=ctx->supplies_enabled;i;i--)
		if(ctx->supplies[i-1U])(void)regulator_disable(ctx->supplies[i-1U]);
	ctx->supplies_enabled=0;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->supplies);i++)if(ctx->supplies[i])
		(void)regulator_set_load(ctx->supplies[i],nt35597_disable_loads[i]);
	return r;
}

static int nt35597_power_off(truly_nt35597*ctx){
	int first=0,r;
	if(ctx->reset_requested&&ctx->reset_gpio&&(r=gpiod_set_value(ctx->reset_gpio,true))!=0)first=r;
	for(unsigned i=ctx->supplies_enabled;i;i--){
		if(!ctx->supplies[i-1U])continue;
		if((r=regulator_disable(ctx->supplies[i-1U]))!=0&&!first)first=r;
	}
	ctx->supplies_enabled=0;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->supplies);i++){
		if(!ctx->supplies[i])continue;
		r=regulator_set_load(ctx->supplies[i],nt35597_disable_loads[i]);
		if(r&&r!=ENOTSUP&&!first)first=r;
	}
	return first;
}

static int nt35597_prepare(display_panel*panel){
	truly_nt35597*ctx=panel?panel->private:NULL;
	int r;
	if(unlikely(!ctx))return EINVAL;
	if((r=nt35597_power_on(ctx))!=0)return r;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->dsi);i++)
		ctx->dsi[i].mode_flags|=MIPI_DSI_MODE_LPM;
	for(size_t i=0;i<ctx->config->command_count;i++){
		const nt35597_command*command=&ctx->config->commands[i];
		if((r=nt35597_write_both(ctx,command->data,command->length))!=0)
			goto fail;
	}
	if((r=nt35597_command_both(ctx,MIPI_DCS_EXIT_SLEEP_MODE))!=0)goto fail;
	msleep(120);
	if((r=nt35597_command_both(ctx,MIPI_DCS_SET_DISPLAY_ON))!=0)goto fail;
	msleep(120);
	return 0;
fail:
	(void)nt35597_power_off(ctx);
	return r;
}

static int nt35597_enable(display_panel*panel){
	return panel&&panel->private?0:EINVAL;
}

static int nt35597_disable(display_panel*panel){
	return panel&&panel->private?0:EINVAL;
}

static int nt35597_unprepare(display_panel*panel){
	truly_nt35597*ctx=panel?panel->private:NULL;
	int first=0,r;
	if(unlikely(!ctx))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->dsi);i++)
		ctx->dsi[i].mode_flags&=~MIPI_DSI_MODE_LPM;
	if((r=nt35597_command_both(ctx,MIPI_DCS_SET_DISPLAY_OFF))!=0)first=r;
	msleep(120);
	if((r=nt35597_command_both(ctx,MIPI_DCS_ENTER_SLEEP_MODE))!=0&&!first)
		first=r;
	if((r=nt35597_power_off(ctx))!=0&&!first)first=r;
	return first;
}

static int nt35597_get_modes(display_panel*panel,display_timing*modes,size_t capacity){
	truly_nt35597*ctx=panel?panel->private:NULL;
	if(unlikely(!ctx||!modes||!capacity))return EINVAL;
	modes[0]=*ctx->config->mode;
	return 1;
}

static const display_panel_ops nt35597_panel_ops={
	.prepare=nt35597_prepare,
	.enable=nt35597_enable,
	.disable=nt35597_disable,
	.unprepare=nt35597_unprepare,
	.get_modes=nt35597_get_modes,
};

static int nt35597_find_hosts(truly_nt35597*ctx,display_mipi_dsi_host**primary,display_mipi_dsi_host**secondary){
	of_node endpoint,controller;
	if(unlikely(!ctx||!ctx->dev||!ctx->dev->parent))return EINVAL;
	*primary=display_mipi_dsi_host_find(&ctx->dev->parent->of);
	if(!*primary)return EPROBE_DEFER;
	if(of_graph_get_endpoint_by_id(&ctx->dev->of,1,0,&endpoint))return ENODEV;
	if(of_graph_get_remote_port_parent(&endpoint,&controller))return ENODEV;
	*secondary=display_mipi_dsi_host_find(&controller);
	return *secondary?0:EPROBE_DEFER;
}

static void nt35597_release(truly_nt35597*ctx){
	if(!ctx)return;
	if(ctx->panel.registered)(void)display_panel_unregister(&ctx->panel);
	for(unsigned i=ARRAY_SIZE(ctx->dsi);i;i--)
		display_mipi_dsi_detach(&ctx->dsi[i-1U]);
	(void)nt35597_power_off(ctx);
	if(ctx->mode_gpio){
		if(ctx->mode_requested)gpiod_free(ctx->mode_gpio);
		gpiod_put(ctx->mode_gpio);
		ctx->mode_gpio=NULL;
		ctx->mode_requested=false;
	}
	if(ctx->reset_gpio){
		if(ctx->reset_requested)gpiod_free(ctx->reset_gpio);
		gpiod_put(ctx->reset_gpio);
		ctx->reset_gpio=NULL;
		ctx->reset_requested=false;
	}
	for(unsigned i=0;i<ARRAY_SIZE(ctx->supplies);i++)if(ctx->supplies[i]){
		regulator_put(ctx->supplies[i]);
		ctx->supplies[i]=NULL;
	}
}

static int truly_nt35597_probe(device*dev){
	truly_nt35597*ctx;
	display_mipi_dsi_host*hosts[2];
	int r;
	if(unlikely(!dev||!(ctx=dev->data)||!dev->of.match))return EINVAL;
	ctx->config=dev->of.match->data;
	if(unlikely(!ctx->config))return EINVAL;
	ctx->dev=dev;
	if((r=nt35597_find_hosts(ctx,&hosts[0],&hosts[1]))!=0)return r;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->supplies);i++){
		errno=0;
		ctx->supplies[i]=regulator_get_optional(
			dev,nt35597_supply_names[i]
		);
		if(!ctx->supplies[i]&&errno!=ENODEV&&errno!=ENOENT&&errno!=0){
			r=errno;
			goto fail;
		}
		errno=0;
	}
	ctx->reset_gpio=gpiod_get(dev,"reset",0);
	if(!ctx->reset_gpio){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=gpiod_request(ctx->reset_gpio,"nt35597-reset"))!=0)goto fail;
	ctx->reset_requested=true;
	if((r=gpiod_direction_output(ctx->reset_gpio,false))!=0)goto fail;
	ctx->mode_gpio=gpiod_get(dev,"mode",0);
	if(!ctx->mode_gpio){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=gpiod_request(ctx->mode_gpio,"nt35597-mode"))!=0)goto fail;
	ctx->mode_requested=true;
	if((r=gpiod_direction_output(ctx->mode_gpio,false))!=0)goto fail;
	for(unsigned i=0;i<ARRAY_SIZE(ctx->dsi);i++){
		r=display_mipi_dsi_device_init(
			&ctx->dsi[i],dev,hosts[i],0,4,MIPI_DSI_FMT_RGB888,
			MIPI_DSI_MODE_VIDEO|MIPI_DSI_MODE_LPM|MIPI_DSI_CLOCK_NON_CONTINUOUS
		);
		if(r)goto fail;
		if((r=display_mipi_dsi_attach(&ctx->dsi[i]))!=0)goto fail;
	}
	ctx->panel=(display_panel){
		.dev=dev,
		.ops=&nt35597_panel_ops,
		.width_mm=ctx->config->width_mm,
		.height_mm=ctx->config->height_mm,
		.private=ctx,
	};
	if((r=display_panel_register(&ctx->panel))!=0)goto fail;
	dev_info(dev,"Truly NT35597 1440x2560 dual-DSI panel");
	return 0;
fail:
	nt35597_release(ctx);
	return r;
}

static int truly_nt35597_remove(device*dev){
	truly_nt35597*ctx=dev?dev->data:NULL;
	int r;
	if(unlikely(!ctx))return EINVAL;
	if(ctx->panel.enabled&&(r=display_panel_disable(&ctx->panel))!=0)return r;
	if(ctx->panel.prepared&&(r=display_panel_unprepare(&ctx->panel))!=0)return r;
	nt35597_release(ctx);
	return 0;
}

static const of_match truly_nt35597_of_match[]={
	{"truly,nt35597-2K-display",&nt35597_sdm845},
	{NULL,NULL},
};

static driver truly_nt35597_driver={
	.id="panel-truly-nt35597",
	.name="Truly NT35597 DSI panel",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(truly_nt35597),
	.probe=truly_nt35597_probe,
	.remove=truly_nt35597_remove,
	.of=(of_match*)truly_nt35597_of_match,
};

REGISTER_DRIVER(truly_nt35597_driver);

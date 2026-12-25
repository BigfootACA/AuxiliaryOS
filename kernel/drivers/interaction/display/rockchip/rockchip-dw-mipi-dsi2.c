/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip glue for the Synopsys DesignWare MIPI-DSI2 host. */

#define TAG "rockchip-dw-mipi-dsi2"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include"../bridge/dw-mipi-dsi2.h"
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include"rockchip.h"

#define DSI2_IPI_DEPTH_565 0x02U
#define DSI2_IPI_DEPTH_6   0x03U
#define DSI2_IPI_DEPTH_8   0x05U
#define DSI2_IPI_DEPTH_10  0x06U

typedef struct rk_dsi2_grf_field{
	uint16_t offset;
	uint8_t low;
	uint8_t high;
}rk_dsi2_grf_field;

typedef enum rk_dsi2_grf_index{
	RK_DSI2_TXREQCLKHS,RK_DSI2_GATING,RK_DSI2_IPI_SHUTDOWN,
	RK_DSI2_IPI_COLORM,RK_DSI2_IPI_DEPTH,RK_DSI2_IPI_FORMAT,
	RK_DSI2_GRF_FIELD_COUNT,
}rk_dsi2_grf_index;

typedef struct rk_dsi2_chip_data{
	uint64_t reg;
	const rk_dsi2_grf_field*fields;
	uint64_t max_lane_rate;
}rk_dsi2_chip_data;

typedef struct rk_dsi2_variant{
	const char*name;
	const rk_dsi2_chip_data*chips;
}rk_dsi2_variant;

typedef struct rockchip_dw_dsi2{
	/* display_output must remain first for display_from_device(). */
	display_output output;
	device*dev;
	const rk_dsi2_variant*variant;
	const rk_dsi2_chip_data*chip;
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	dw_mipi_dsi2*controller;
	regmap*grf;
	phy*dphy;
	phy_configure_opts_mipi_dphy config;
	uint8_t*base;
	uint64_t lane_rate;
	unsigned lane_mbps;
	unsigned vp_id;
	unsigned port;
	uint32_t format;
}rockchip_dw_dsi2;

static uint32_t rk_dsi2_format_bpp(uint32_t format){
	switch(format){
	case MIPI_DSI_FMT_RGB888:
	case MIPI_DSI_FMT_RGB666:return 24U;
	case MIPI_DSI_FMT_RGB666_PACKED:return 18U;
	case MIPI_DSI_FMT_RGB565:return 16U;
	case MIPI_DSI_FMT_RGB101010:return 30U;
	default:return 0;
	}
}

static int rk_dsi2_grf_write(rockchip_dw_dsi2*d,rk_dsi2_grf_index index,uint32_t value){
	const rk_dsi2_grf_field*f;
	uint32_t width,mask;
	if(unlikely(!d||!d->chip||!d->chip->fields||index>=RK_DSI2_GRF_FIELD_COUNT))RET(EINVAL);
	f=&d->chip->fields[index];
	if(f->high<f->low||f->high>15U)RET(EINVAL);
	width=(uint32_t)f->high-f->low+1U;
	mask=(uint32_t)BITMASK_SHIFT(width,f->low);
	return regmap_write(
		d->grf,f->offset,(mask<<16)|((value<<f->low)&mask)
	);
}

static int rk_dsi2_phy_init(void*private){
	rockchip_dw_dsi2*d=private;
	int r;
	if(unlikely(!d||!d->dphy))RET(EINVAL);
	CHKRET(phy_init(d->dphy));
	if((r=phy_set_mode(d->dphy,PHY_MODE_MIPI_DPHY,0))!=0){
		phy_exit(d->dphy);
		return r;
	}
	if((r=phy_configure(d->dphy,&d->config))!=0){
		phy_exit(d->dphy);
		return r;
	}
	return 0;
}

static void rk_dsi2_phy_exit(void*private){
	rockchip_dw_dsi2*d=private;
	if(d&&d->dphy)phy_exit(d->dphy);
}

static int rk_dsi2_phy_power_on(void*private){
	rockchip_dw_dsi2*d=private;
	if(d&&d->dphy)
		return phy_power_on(d->dphy);
	return EINVAL;
}

static void rk_dsi2_phy_power_off(void*private){
	rockchip_dw_dsi2*d=private;
	if(d&&d->dphy)phy_power_off(d->dphy);
}

static int rk_dsi2_get_interface(void*private,dw_mipi_dsi2_phy_iface*iface){
	(void)private;
	if(unlikely(!iface))RET(EINVAL);
	*iface=(dw_mipi_dsi2_phy_iface){
		.ppi_width=16,
		.phy_type=DW_MIPI_DSI2_DPHY,
	};
	return 0;
}

static int rk_dsi2_get_lane_mbps(void*private,const display_timing*mode,uint32_t mode_flags,unsigned lanes,uint32_t format,unsigned*lane_mbps){
	rockchip_dw_dsi2*d=private;
	uint64_t pixel,rate;
	unsigned bpp=rk_dsi2_format_bpp(format);
	if(unlikely(!d||!mode||!lane_mbps||!lanes||lanes>4U||!bpp))
		RET(EINVAL);
	pixel=(uint64_t)mode->clock_khz*1000U;
	if(pixel>UINT64_MAX/bpp)RET(EOVERFLOW);
	rate=(pixel*bpp+lanes-1U)/lanes;
	if(mode_flags&MIPI_DSI_MODE_VIDEO_BURST){
		if(rate>UINT64_MAX/10U)RET(EOVERFLOW);
		rate=(rate*10U+8U)/9U;
	}
	if(rate<80000000ULL||rate>d->chip->max_lane_rate)RET(ERANGE);
	CHKRET(phy_mipi_dphy_get_default_config_for_hsclk(rate,lanes,&d->config));
	d->lane_rate=rate;
	d->lane_mbps=(unsigned)((rate+999999U)/1000000U);
	d->format=format;
	*lane_mbps=d->lane_mbps;
	return 0;
}

static int rk_dsi2_get_timing(void*private,unsigned lane_mbps,dw_mipi_dsi2_phy_timing*timing){
	rockchip_dw_dsi2*d=private;
	uint64_t hstx,period,value;
	if(unlikely(!d||!timing||!lane_mbps))RET(EINVAL);
	hstx=((uint64_t)lane_mbps*1000000U+8U)/16U;
	if(!hstx)RET(ERANGE);
	period=(1000000000000ULL+hstx-1U)/hstx;
	value=(uint64_t)d->config.lpx+d->config.hs_prepare+d->config.hs_zero;
	if(value>(UINT64_MAX>>16))RET(EOVERFLOW);
	timing->data_lp2hs=(uint32_t)(((value<<16)+period/2U)/period);
	value=(uint64_t)d->config.hs_trail+d->config.hs_exit;
	if(value>(UINT64_MAX>>16))RET(EOVERFLOW);
	timing->data_hs2lp=(uint32_t)(((value<<16)+period/2U)/period);
	return 0;
}

static const dw_mipi_dsi2_phy_ops rk_dsi2_phy_ops={
	.init=rk_dsi2_phy_init,
	.exit=rk_dsi2_phy_exit,
	.power_on=rk_dsi2_phy_power_on,
	.power_off=rk_dsi2_phy_power_off,
	.get_interface=rk_dsi2_get_interface,
	.get_lane_mbps=rk_dsi2_get_lane_mbps,
	.get_timing=rk_dsi2_get_timing,
};

static int rk_dsi2_mode_valid(void*private,const display_timing*mode,uint32_t mode_flags,unsigned lanes,uint32_t format){
	rockchip_dw_dsi2*d=private;
	uint64_t rate;
	unsigned bpp=rk_dsi2_format_bpp(format);
	if(unlikely(!d||!mode||!mode->clock_khz||!lanes||lanes>4U||!bpp))
		RET(EINVAL);
	rate=(uint64_t)mode->clock_khz*1000U*bpp;
	rate=(rate+lanes-1U)/lanes;
	if(mode_flags&MIPI_DSI_MODE_VIDEO_BURST)rate=(rate*10U+8U)/9U;
	return rate>=80000000ULL&&rate<=d->chip->max_lane_rate?0:ERANGE;
}

static int rk_dsi2_enable(void*private,const display_timing*mode,uint32_t format){
	rockchip_dw_dsi2*d=private;
	uint32_t depth;
	int r;
	(void)mode;
	if(unlikely(!d))RET(EINVAL);
	switch(format){
	case MIPI_DSI_FMT_RGB565:depth=DSI2_IPI_DEPTH_565;break;
	case MIPI_DSI_FMT_RGB666:
	case MIPI_DSI_FMT_RGB666_PACKED:depth=DSI2_IPI_DEPTH_6;break;
	case MIPI_DSI_FMT_RGB888:depth=DSI2_IPI_DEPTH_8;break;
	case MIPI_DSI_FMT_RGB101010:depth=DSI2_IPI_DEPTH_10;break;
	default:RET(EINVAL);
	}
	r=rockchip_display_select_output(
		d->crtc,ROCKCHIP_DISPLAY_OUTPUT_DSI,d->port
	);
	if(r)return r;
	return rk_dsi2_grf_write(d,RK_DSI2_IPI_DEPTH,depth);
}

static void rk_dsi2_disable(void*private){
	(void)private;
}

static const rk_dsi2_grf_field rk3576_fields[RK_DSI2_GRF_FIELD_COUNT]={
	[RK_DSI2_TXREQCLKHS]={0x0028,1,1},
	[RK_DSI2_GATING]={0x0028,0,0},
	[RK_DSI2_IPI_SHUTDOWN]={0x0028,3,3},
	[RK_DSI2_IPI_COLORM]={0x0028,2,2},
	[RK_DSI2_IPI_DEPTH]={0x0028,8,11},
	[RK_DSI2_IPI_FORMAT]={0x0028,4,7},
};

static const rk_dsi2_grf_field rk3588_dsi0_fields[RK_DSI2_GRF_FIELD_COUNT]={
	[RK_DSI2_TXREQCLKHS]={0x0000,11,11},
	[RK_DSI2_GATING]={0x0000,10,10},
	[RK_DSI2_IPI_SHUTDOWN]={0x0000,9,9},
	[RK_DSI2_IPI_COLORM]={0x0000,8,8},
	[RK_DSI2_IPI_DEPTH]={0x0000,4,7},
	[RK_DSI2_IPI_FORMAT]={0x0000,0,3},
};

static const rk_dsi2_grf_field rk3588_dsi1_fields[RK_DSI2_GRF_FIELD_COUNT]={
	[RK_DSI2_TXREQCLKHS]={0x0004,11,11},
	[RK_DSI2_GATING]={0x0004,10,10},
	[RK_DSI2_IPI_SHUTDOWN]={0x0004,9,9},
	[RK_DSI2_IPI_COLORM]={0x0004,8,8},
	[RK_DSI2_IPI_DEPTH]={0x0004,4,7},
	[RK_DSI2_IPI_FORMAT]={0x0004,0,3},
};

static const rk_dsi2_chip_data rk3576_chips[]={
	{0x27d80000ULL,rk3576_fields,2500000000ULL},{},
};

static const rk_dsi2_chip_data rk3588_chips[]={
	{0xfde20000ULL,rk3588_dsi0_fields,4500000000ULL},
	{0xfde30000ULL,rk3588_dsi1_fields,4500000000ULL},{},
};

static const rk_dsi2_variant rk3576_variant={"RK3576",rk3576_chips};
static const rk_dsi2_variant rk3588_variant={"RK3588",rk3588_chips};

static void rk_dsi2_release(rockchip_dw_dsi2*d){
	if(!d)return;
	phy_put(d->dphy);
	d->dphy=NULL;
}

static int rockchip_dw_dsi2_probe(device*dev){
	rockchip_dw_dsi2*d;
	const rk_dsi2_variant*variant;
	dw_mipi_dsi2_plat_data platform;
	const char*name;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->of.match))RET(ENODEV);
	variant=dev->of.match->data;
	if(unlikely(!variant||!dev->res||dev->res->length<0x46cU))RET(ENODEV);
	d->dev=dev;
	d->variant=variant;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	for(size_t i=0;variant->chips[i].reg;i++)if(variant->chips[i].reg==dev->res->base){
		d->chip=&variant->chips[i];
		d->port=(unsigned)i;
		break;
	}
	if(!d->chip)RET(ENODEV);
	d->grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,grf");
	if(!d->grf){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	d->dphy=phy_get(dev,"dcphy");
	if(!d->dphy){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(!(d->pipeline=rockchip_display_pipeline())){
		r=EPROBE_DEFER;
		goto fail;
	}
	r=rockchip_display_find_endpoint(
		dev,0,&d->plane,&d->crtc,&d->vp_id
	);
	if(r){
		if(r==ENODEV)r=EPROBE_DEFER;
		goto fail;
	}
	name=d->port?"DSI-2":"DSI-1";
	platform=(dw_mipi_dsi2_plat_data){
		.output_name=name,
		.max_data_lanes=4,
		.private=d,
		.phy_ops=&rk_dsi2_phy_ops,
		.mode_valid=rk_dsi2_mode_valid,
		.enable=rk_dsi2_enable,
		.disable=rk_dsi2_disable,
	};
	r=dw_mipi_dsi2_bind(
		&d->controller,&d->output,dev,d->base,(size_t)dev->res->length,
		d->pipeline,d->plane,d->crtc,&platform
	);
	if(r)goto fail;
	dev_info(
		dev,"%s DW-MIPI-DSI2%u on VP%u",
		variant->name,d->port,d->vp_id
	);
	return 0;
fail:
	rk_dsi2_release(d);
	return r;
}

static int rockchip_dw_dsi2_remove(device*dev){
	rockchip_dw_dsi2*d=dev?dev->data:NULL;
	int r;
	if(unlikely(!d))RET(EINVAL);
	if(d->controller){
		if((r=dw_mipi_dsi2_unbind(d->controller))!=0)return r;
		d->controller=NULL;
	}
	rk_dsi2_release(d);
	return 0;
}

static const of_match rockchip_dw_dsi2_of_match[]={
	{"rockchip,rk3576-mipi-dsi2",&rk3576_variant},
	{"rockchip,rk3588-mipi-dsi2",&rk3588_variant},
	{NULL,NULL},
};

static display_driver rockchip_dw_dsi2_driver={
	.driver={
		.id="rockchip-dw-mipi-dsi2",
		.name="Rockchip DW-MIPI-DSI2",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(rockchip_dw_dsi2),
		.probe=rockchip_dw_dsi2_probe,
		.remove=rockchip_dw_dsi2_remove,
		.of=(of_match*)rockchip_dw_dsi2_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.irq=true,
		},
	},
	.ops=&display_pipeline_ops,
};

REGISTER_DRIVER(rockchip_dw_dsi2_driver);

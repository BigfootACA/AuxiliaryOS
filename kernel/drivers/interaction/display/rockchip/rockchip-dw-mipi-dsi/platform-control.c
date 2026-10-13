/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip display pipeline and GRF control for DW-MIPI-DSI. */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include"rockchip-dsi.h"
#include"../rockchip.h"

static int rockchip_dsi_enable_clocks(rockchip_dw_dsi*dsi){
	clk*clocks[]={dsi->pclk,dsi->ref,dsi->grf_clk};
	for(size_t i=0;i<ARRAY_SIZE(clocks);i++)if(clocks[i]){
		int r=clk_prepare_enable(clocks[i]);
		if(r){
			for(size_t j=i;j>0;j--)if(clocks[j-1U])clk_disable_unprepare(clocks[j-1U]);
			return r;
		}
	}
	dsi->clocks_on=true;
	return 0;
}

static void rockchip_dsi_disable_clocks(rockchip_dw_dsi*dsi){
	if(!dsi||!dsi->clocks_on)return;
	if(dsi->grf_clk)clk_disable_unprepare(dsi->grf_clk);
	if(dsi->ref)clk_disable_unprepare(dsi->ref);
	clk_disable_unprepare(dsi->pclk);
	dsi->clocks_on=false;
}

static int rockchip_dsi_configure_grf(rockchip_dw_dsi*dsi){
	const rk_dsi_chip_data*chip=dsi->chip;
	uint32_t value;
	int r;
	if(chip->lanecfg1_reg>=0){
		value=rockchip_dsi_write_mask(chip->lanecfg1_mask,chip->lanecfg1_value);
		r=regmap_write(dsi->grf,(uint32_t)chip->lanecfg1_reg,value);
		if(r)return r;
	}
	if(chip->lanecfg2_reg>=0){
		value=rockchip_dsi_write_mask(chip->lanecfg2_mask,chip->lanecfg2_value);
		r=regmap_write(dsi->grf,(uint32_t)chip->lanecfg2_reg,value);
		if(r)return r;
	}
	if(chip->enable_reg>=0){
		value=rockchip_dsi_write_mask(chip->enable_mask,chip->enable_value);
		r=regmap_write(dsi->grf,(uint32_t)chip->enable_reg,value);
		if(r)return r;
	}
	if(chip->lcdsel_reg>=0){
		value=dsi->vp_id?chip->lcdsel_mask:0;
		value=rockchip_dsi_write_mask(chip->lcdsel_mask,value);
		r=regmap_write(dsi->grf,(uint32_t)chip->lcdsel_reg,value);
		if(r)return r;
	}
	return 0;
}

int rockchip_dsi_platform_enable(void*private,const display_timing*mode,uint32_t format){
	rockchip_dw_dsi*dsi=private;
	int r;
	(void)mode;
	if(!dsi||!rockchip_dsi_format_bpp(format))return EINVAL;
	if((r=rockchip_dsi_tx_claim(dsi,true)))return r;
	if((r=rockchip_dsi_enable_clocks(dsi)))goto fail_usage;
	r=rockchip_display_select_output(dsi->crtc,ROCKCHIP_DISPLAY_OUTPUT_DSI,dsi->port);
	if(r)goto fail_clocks;
	if((r=rockchip_dsi_configure_grf(dsi)))goto fail_clocks;
	return 0;
fail_clocks:
	rockchip_dsi_disable_clocks(dsi);
fail_usage:
	rockchip_dsi_tx_release(dsi,true);
	return r;
}

void rockchip_dsi_platform_disable(void*private){
	rockchip_dw_dsi*dsi=private;
	rockchip_dsi_disable_clocks(dsi);
	rockchip_dsi_tx_release(dsi,true);
}

int rockchip_dsi_mode_valid(void*private,const display_timing*mode,uint32_t mode_flags,unsigned lanes,uint32_t format){
	uint64_t rate;
	unsigned bpp=rockchip_dsi_format_bpp(format);
	(void)private;
	(void)mode_flags;
	if(!mode||!lanes||!bpp)return EINVAL;
	rate=(uint64_t)mode->clock_khz*1000U*bpp*10U/((uint64_t)lanes*8U);
	if(rate>1500000000ULL)return ERANGE;
	return 0;
}

int rockchip_dsi_host_attach(void*private,unsigned lanes,uint32_t format,uint32_t mode_flags){
	rockchip_dw_dsi*dsi=private;
	(void)lanes;
	(void)format;
	(void)mode_flags;
	return rockchip_dsi_tx_claim(dsi,false);
}

void rockchip_dsi_host_detach(void*private){
	rockchip_dsi_tx_release(private,false);
}

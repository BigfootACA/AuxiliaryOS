/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip DW-MIPI-DSI clock, reset, PHY, and GRF resources. */

#include<defines.h>
#include<errno.h>
#include"rockchip-dsi.h"
#include<kernel/core/kernel.h>

void rockchip_dsi_release_resources(rockchip_dw_dsi*dsi){
	if(!dsi)return;
	if(dsi->apb_reset){
		(void)reset_control_assert(dsi->apb_reset);
		reset_control_put(dsi->apb_reset);
		dsi->apb_reset=NULL;
	}
	phy_put(dsi->dphy);
	dsi->dphy=NULL;
	clk_put(dsi->grf_clk);
	dsi->grf_clk=NULL;
	clk_put(dsi->phy_cfg);
	dsi->phy_cfg=NULL;
	clk_put(dsi->ref);
	dsi->ref=NULL;
	clk_put(dsi->pclk);
	dsi->pclk=NULL;
}

int rockchip_dsi_get_resources(rockchip_dw_dsi*dsi){
	int r;
	dsi->grf=syscon_regmap_lookup_by_phandle(dsi->dev,"rockchip,grf");
	if(!dsi->grf)return errno?:EPROBE_DEFER;
	dsi->dphy=phy_get_optional(dsi->dev,"dphy");
	if(!dsi->dphy&&errno)return errno;
	if(!dsi->dphy&&dsi->variant->external_phy_required)return ENODEV;
	dsi->pclk=clk_get(dsi->dev,"pclk");
	if(!dsi->pclk)return errno?:EPROBE_DEFER;
	if(!dsi->dphy){
		dsi->ref=clk_get(dsi->dev,"ref");
		if(!dsi->ref)return errno?:EPROBE_DEFER;
	}
	if(dsi->chip->flags&RK_DSI_NEEDS_PHY_CFG_CLK){
		dsi->phy_cfg=clk_get(dsi->dev,"phy_cfg");
		if(!dsi->phy_cfg)return errno?:EPROBE_DEFER;
	}
	if(dsi->chip->flags&RK_DSI_NEEDS_GRF_CLK){
		dsi->grf_clk=clk_get(dsi->dev,"grf");
		if(!dsi->grf_clk)return errno?:EPROBE_DEFER;
	}
	dsi->apb_reset=reset_control_get_optional(dsi->dev,"apb");
	if(!dsi->apb_reset&&errno)return errno;
	if(dsi->apb_reset){
		if((r=clk_prepare_enable(dsi->pclk)))return r;
		r=reset_control_assert(dsi->apb_reset);
		if(!r){
			usleep(10);
			r=reset_control_deassert(dsi->apb_reset);
		}
		clk_disable_unprepare(dsi->pclk);
		if(r)return r;
	}
	return 0;
}

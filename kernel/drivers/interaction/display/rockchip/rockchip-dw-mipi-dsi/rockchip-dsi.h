/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_ROCKCHIP_DW_MIPI_DSI_ROCKCHIP_DSI_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_ROCKCHIP_DW_MIPI_DSI_ROCKCHIP_DSI_H

#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/interaction/display/display.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/task/sync.h>
#include<kernel/core/regmap.h>
#include"../../bridge/dw-mipi-dsi.h"

#define RK_DSI_NEEDS_PHY_CFG_CLK BIT(0)
#define RK_DSI_NEEDS_GRF_CLK BIT(1)

typedef struct rk_dsi_chip_data{
	uint64_t reg;
	int32_t lcdsel_reg;
	int32_t lanecfg1_reg;
	int32_t lanecfg2_reg;
	int32_t enable_reg;
	uint32_t lcdsel_mask;
	uint32_t lanecfg1_mask;
	uint32_t lanecfg1_value;
	uint32_t lanecfg2_mask;
	uint32_t lanecfg2_value;
	uint32_t enable_mask;
	uint32_t enable_value;
	unsigned flags;
	unsigned max_data_lanes;
	bool rk3399_tx1rx1;
}rk_dsi_chip_data;

typedef struct rk_dsi_variant{
	const char*name;
	const rk_dsi_chip_data*chips;
	bool external_phy_required;
}rk_dsi_variant;

typedef struct rk_dsi_phy_range{
	unsigned max_mbps;
	uint8_t hsfreqrange;
	uint8_t icpctrl;
	uint8_t lpfctrl;
}rk_dsi_phy_range;

typedef struct rockchip_dw_dsi{
	display_output output;
	device*dev;
	const rk_dsi_variant*variant;
	const rk_dsi_chip_data*chip;
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	dw_mipi_dsi*controller;
	regmap*grf;
	clk*pclk;
	clk*ref;
	clk*phy_cfg;
	clk*grf_clk;
	reset_control*apb_reset;
	phy*dphy;
	phy_configure_opts_mipi_dphy dphy_config;
	phy_configure_opts_mipi_dphy rx_config;
	phy rx_phy;
	phy*rx_phys[1];
	phy_provider rx_provider;
	mutex usage_lock;
	uint8_t*base;
	unsigned lane_mbps;
	unsigned input_div;
	unsigned feedback_div;
	unsigned vp_id;
	unsigned port;
	unsigned tx_users;
	uint32_t format;
	bool clocks_on;
	bool platform_claimed;
	bool rx_provider_registered;
	bool rx_in_use;
	bool rx_powered;
}rockchip_dw_dsi;

extern uint32_t rockchip_dsi_write_mask(uint32_t mask,uint32_t value);
extern int rockchip_dsi_tx_claim(rockchip_dw_dsi*dsi,bool platform);
extern void rockchip_dsi_tx_release(rockchip_dw_dsi*dsi,bool platform);
extern int rockchip_dsi_rx_claim(rockchip_dw_dsi*dsi);
extern void rockchip_dsi_rx_release(rockchip_dw_dsi*dsi);
extern unsigned rockchip_dsi_format_bpp(uint32_t format);
extern const rk_dsi_phy_range*rockchip_dsi_phy_range_find(unsigned lane_mbps);
extern void rockchip_dsi_phy_test_write(rockchip_dw_dsi*dsi,uint8_t code,uint8_t data);

extern const dw_mipi_dsi_phy_ops rockchip_dsi_phy_ops;
extern int rockchip_dsi_platform_enable(void*private,const display_timing*mode,uint32_t format);
extern void rockchip_dsi_platform_disable(void*private);
extern int rockchip_dsi_mode_valid(void*private,const display_timing*mode,uint32_t mode_flags,unsigned lanes,uint32_t format);
extern int rockchip_dsi_host_attach(void*private,unsigned lanes,uint32_t format,uint32_t mode_flags);
extern void rockchip_dsi_host_detach(void*private);
extern int rockchip_dsi_register_rx_provider(rockchip_dw_dsi*dsi);
extern int rockchip_dsi_get_resources(rockchip_dw_dsi*dsi);
extern void rockchip_dsi_release_resources(rockchip_dw_dsi*dsi);

extern const rk_dsi_variant rockchip_dsi_px30_variant;
extern const rk_dsi_variant rockchip_dsi_rk3128_variant;
extern const rk_dsi_variant rockchip_dsi_rk3288_variant;
extern const rk_dsi_variant rockchip_dsi_rk3368_variant;
extern const rk_dsi_variant rockchip_dsi_rk3399_variant;
extern const rk_dsi_variant rockchip_dsi_rk3506_variant;
extern const rk_dsi_variant rockchip_dsi_rk3568_variant;
extern const rk_dsi_variant rockchip_dsi_rv1126_variant;

#endif

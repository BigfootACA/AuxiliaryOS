/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Per-SoC Rockchip DW-MIPI-DSI register descriptions. */

#include"rockchip-dsi.h"
#include"rockchip-dsi-registers.h"

#define PX30_DSI_LANE_MASK (PX30_DSI_FORCETXSTOPMODE|PX30_DSI_FORCERXMODE|PX30_DSI_TURNDISABLE)
#define RK3128_DSI_LANE_MASK (RK3128_DSI_FORCETXSTOPMODE|RK3128_DSI_FORCERXMODE|RK3128_DSI_TURNDISABLE)
#define RK3368_DSI_LANE_MASK (RK3368_DSI_FORCETXSTOPMODE|RK3368_DSI_FORCERXMODE|RK3368_DSI_TURNDISABLE)
#define RK3399_DSI0_LANE_MASK (RK3399_DSI0_TURNREQUEST|RK3399_DSI0_TURNDISABLE|RK3399_DSI0_FORCETXSTOPMODE|RK3399_DSI0_FORCERXMODE)
#define RK3399_DSI1_LANE_MASK (RK3399_DSI1_TURNDISABLE|RK3399_DSI1_FORCETXSTOPMODE|RK3399_DSI1_FORCERXMODE|RK3399_DSI1_ENABLE)
#define RK3399_DSI1_PHY_MASK (RK3399_TXRX_MASTERSLAVEZ|RK3399_TXRX_ENABLECLK|RK3399_TXRX_BASEDIR)
#define RK3399_DSI1_PHY_VALUE (RK3399_TXRX_MASTERSLAVEZ|RK3399_TXRX_ENABLECLK)
#define RK3506_DSI_LANE_MASK (RK3506_DSI_FORCETXSTOPMODE|RK3506_DSI_TURNDISABLE|RK3506_DSI_FORCERXMODE)
#define RK3568_DSI_LANE_MASK (RK3568_DSI_SKEWCALHS|RK3568_DSI_FORCETXSTOPMODE|RK3568_DSI_TURNDISABLE|RK3568_DSI_FORCERXMODE)
#define RV1126_DSI_LANE_MASK (RV1126_DSI_FORCETXSTOPMODE|RV1126_DSI_TURNDISABLE|RV1126_DSI_FORCERXMODE)

static const rk_dsi_chip_data px30_chips[]={
	{
		.reg=0xff450000ULL,
		.lcdsel_reg=PX30_GRF_PD_VO_CON1,
		.lanecfg1_reg=PX30_GRF_PD_VO_CON1,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lcdsel_mask=PX30_DSI_LCDC_SEL,
		.lanecfg1_mask=PX30_DSI_LANE_MASK,
		.max_data_lanes=4,
	},
	{},
};

static const rk_dsi_chip_data rk3128_chips[]={
	{
		.reg=0x10110000ULL,
		.lcdsel_reg=-1,
		.lanecfg1_reg=RK3128_GRF_LVDS_CON0,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lanecfg1_mask=RK3128_DSI_LANE_MASK,
		.max_data_lanes=4,
	},
	{},
};

static const rk_dsi_chip_data rk3288_chips[]={
	{
		.reg=0xff960000ULL,
		.lcdsel_reg=RK3288_GRF_SOC_CON6,
		.lanecfg1_reg=-1,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lcdsel_mask=RK3288_DSI0_LCDC_SEL,
		.max_data_lanes=4,
	},
	{
		.reg=0xff964000ULL,
		.lcdsel_reg=RK3288_GRF_SOC_CON6,
		.lanecfg1_reg=-1,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lcdsel_mask=RK3288_DSI1_LCDC_SEL,
		.max_data_lanes=4,
	},
	{},
};

static const rk_dsi_chip_data rk3368_chips[]={
	{
		.reg=0xff960000ULL,
		.lcdsel_reg=-1,
		.lanecfg1_reg=RK3368_GRF_SOC_CON7,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lanecfg1_mask=RK3368_DSI_LANE_MASK,
		.max_data_lanes=4,
	},
	{},
};

static const rk_dsi_chip_data rk3399_chips[]={
	{
		.reg=0xff960000ULL,
		.lcdsel_reg=RK3399_GRF_SOC_CON20,
		.lanecfg1_reg=RK3399_GRF_SOC_CON22,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lcdsel_mask=RK3399_DSI0_LCDC_SEL,
		.lanecfg1_mask=RK3399_DSI0_LANE_MASK,
		.flags=RK_DSI_NEEDS_PHY_CFG_CLK|RK_DSI_NEEDS_GRF_CLK,
		.max_data_lanes=4,
	},
	{
		.reg=0xff968000ULL,
		.lcdsel_reg=RK3399_GRF_SOC_CON20,
		.lanecfg1_reg=RK3399_GRF_SOC_CON23,
		.lanecfg2_reg=RK3399_GRF_SOC_CON24,
		.enable_reg=RK3399_GRF_SOC_CON23,
		.lcdsel_mask=RK3399_DSI1_LCDC_SEL,
		.lanecfg1_mask=RK3399_DSI1_LANE_MASK,
		.lanecfg2_mask=RK3399_DSI1_PHY_MASK,
		.lanecfg2_value=RK3399_DSI1_PHY_VALUE,
		.enable_mask=RK3399_DSI1_ENABLE,
		.enable_value=RK3399_DSI1_ENABLE,
		.flags=RK_DSI_NEEDS_PHY_CFG_CLK|RK_DSI_NEEDS_GRF_CLK,
		.max_data_lanes=4,
		.rk3399_tx1rx1=true,
	},
	{},
};

static const rk_dsi_chip_data rk3506_chips[]={
	{
		.reg=0xff640000ULL,
		.lcdsel_reg=-1,
		.lanecfg1_reg=RK3506_SYS_GRF_SOC_CON6,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lanecfg1_mask=RK3506_DSI_LANE_MASK,
		.max_data_lanes=2,
	},
	{},
};

static const rk_dsi_chip_data rk3568_chips[]={
	{
		.reg=0xfe060000ULL,
		.lcdsel_reg=-1,
		.lanecfg1_reg=RK3568_GRF_VO_CON2,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lanecfg1_mask=RK3568_DSI_LANE_MASK,
		.max_data_lanes=4,
	},
	{
		.reg=0xfe070000ULL,
		.lcdsel_reg=-1,
		.lanecfg1_reg=RK3568_GRF_VO_CON3,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lanecfg1_mask=RK3568_DSI_LANE_MASK,
		.max_data_lanes=4,
	},
	{},
};

static const rk_dsi_chip_data rv1126_chips[]={
	{
		.reg=0xffb30000ULL,
		.lcdsel_reg=-1,
		.lanecfg1_reg=RV1126_GRF_DSIPHY_CON,
		.lanecfg2_reg=-1,
		.enable_reg=-1,
		.lanecfg1_mask=RV1126_DSI_LANE_MASK,
		.max_data_lanes=4,
	},
	{},
};

const rk_dsi_variant rockchip_dsi_px30_variant={"PX30",px30_chips,true};
const rk_dsi_variant rockchip_dsi_rk3128_variant={"RK3128",rk3128_chips,true};
const rk_dsi_variant rockchip_dsi_rk3288_variant={"RK3288",rk3288_chips,false};
const rk_dsi_variant rockchip_dsi_rk3368_variant={"RK3368",rk3368_chips,true};
const rk_dsi_variant rockchip_dsi_rk3399_variant={"RK3399",rk3399_chips,false};
const rk_dsi_variant rockchip_dsi_rk3506_variant={"RK3506",rk3506_chips,true};
const rk_dsi_variant rockchip_dsi_rk3568_variant={"RK3568",rk3568_chips,true};
const rk_dsi_variant rockchip_dsi_rv1126_variant={"RV1126",rv1126_chips,true};

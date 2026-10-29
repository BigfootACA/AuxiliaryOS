/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_ROCKCHIP_DW_HDMI_DATA_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_ROCKCHIP_DW_HDMI_DATA_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>

#define RK3288_GRF_SOC_CON6 0x025cU
#define RK3288_HDMI_LCDC_SEL BIT(4)
#define RK3399_GRF_SOC_CON20 0x6250U
#define RK3399_HDMI_LCDC_SEL BIT(6)
#define RK3568_GRF_VO_CON1 0x0364U
#define RK3568_HDMI_SDAIN BIT(15)
#define RK3568_HDMI_SCLIN BIT(14)

#define RK_HDMI_MPLL_COUNT 13
#define RK_HDMI_PHY_COUNT 4

typedef struct rockchip_hdmi_variant{
	const char*name;
	uint32_t max_clock_khz;
	int32_t lcdsel_reg;
	uint32_t lcdsel_mask;
	bool rk3568_io;
	bool prefer_external_phy;
}rockchip_hdmi_variant;

typedef struct rockchip_mpll_entry{
	uint32_t max_clock;
	uint16_t cpce;
	uint16_t gmp;
}rockchip_mpll_entry;

typedef struct rockchip_phy_entry{
	uint32_t max_clock;
	uint16_t sym;
	uint16_t term;
	uint16_t vlev;
}rockchip_phy_entry;

extern const rockchip_mpll_entry rockchip_mpll[RK_HDMI_MPLL_COUNT];
extern const rockchip_phy_entry rockchip_phy_table[RK_HDMI_PHY_COUNT];
extern const rockchip_hdmi_variant rk3228_hdmi;
extern const rockchip_hdmi_variant rk3288_hdmi;
extern const rockchip_hdmi_variant rk3328_hdmi;
extern const rockchip_hdmi_variant rk3368_hdmi;
extern const rockchip_hdmi_variant rk3399_hdmi;
extern const rockchip_hdmi_variant rk3568_hdmi;

#endif

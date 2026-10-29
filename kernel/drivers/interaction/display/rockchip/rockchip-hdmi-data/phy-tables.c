/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"rockchip-dw-hdmi-data.h"

static const rockchip_mpll_entry rockchip_mpll[]={
	{30666000U,0x00b3,0x0000},{36800000U,0x00b3,0x0000},
	{46000000U,0x00b3,0x0000},{61333000U,0x0072,0x0001},
	{73600000U,0x0072,0x0001},{92000000U,0x0072,0x0001},
	{122666000U,0x0051,0x0002},{147200000U,0x0051,0x0002},
	{184000000U,0x0051,0x0002},{226666000U,0x0040,0x0003},
	{272000000U,0x0040,0x0003},{340000000U,0x0040,0x0003},
	{600000000U,0x1a40,0x0003},
};

static const rockchip_phy_entry rockchip_phy_table[]={
	{74250000U,0x8009,0x0004,0x0272},
	{165000000U,0x802b,0x0004,0x0209},
	{297000000U,0x8039,0x0005,0x028d},
	{594000000U,0x8039,0x0000,0x019d},
};

static const rockchip_hdmi_phy_data hdmi_phy_data={
	.mpll=rockchip_mpll,
	.mpll_count=ARRAY_SIZE(rockchip_mpll),
	.table=rockchip_phy_table,
	.table_count=ARRAY_SIZE(rockchip_phy_table),
};

REGISTER_ROCKCHIP_HDMI_PHY_DATA(hdmi_phy_data);

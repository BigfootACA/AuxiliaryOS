/* SPDX-License-Identifier: GPL-2.0-or-later */

#include"rockchip-usb2phy.h"
#include"hardware-data.h"

#define RK_CFG_SET(_name) \
	static const rockchip_usb2phy_cfg_set _name##_cfg_set={ \
		.cfgs=_name##_phy_cfgs, \
		.count=ARRAYLEN(_name##_phy_cfgs)-1, \
	}

RK_CFG_SET(rk3036);
RK_CFG_SET(rk3128);
RK_CFG_SET(rk3228);
RK_CFG_SET(rk3308);
RK_CFG_SET(rk3328);
RK_CFG_SET(rk3366);
RK_CFG_SET(rk3399);
RK_CFG_SET(rk3528);
RK_CFG_SET(rk3562);
RK_CFG_SET(rk3568);
RK_CFG_SET(rk3576);
RK_CFG_SET(rk3588);
RK_CFG_SET(rv1108);

static const of_match rockchip_usb2phy_of_match[]={
	{"rockchip,px30-usb2phy",&rk3328_cfg_set},
	{"rockchip,rk3036-usb2phy",&rk3036_cfg_set},
	{"rockchip,rk3128-usb2phy",&rk3128_cfg_set},
	{"rockchip,rk3228-usb2phy",&rk3228_cfg_set},
	{"rockchip,rk3308-usb2phy",&rk3308_cfg_set},
	{"rockchip,rk3328-usb2phy",&rk3328_cfg_set},
	{"rockchip,rk3366-usb2phy",&rk3366_cfg_set},
	{"rockchip,rk3399-usb2phy",&rk3399_cfg_set},
	{"rockchip,rk3528-usb2phy",&rk3528_cfg_set},
	{"rockchip,rk3562-usb2phy",&rk3562_cfg_set},
	{"rockchip,rk3568-usb2phy",&rk3568_cfg_set},
	{"rockchip,rk3576-usb2phy",&rk3576_cfg_set},
	{"rockchip,rk3588-usb2phy",&rk3588_cfg_set},
	{"rockchip,rv1108-usb2phy",&rv1108_cfg_set},
	{NULL,NULL},
};

static driver rockchip_usb2phy_driver={
	.id="rockchip-usb2phy",
	.name="Rockchip Innosilicon USB2 PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_usb2phy),
	.probe=rockchip_usb2phy_probe,
	.of=(of_match*)rockchip_usb2phy_of_match,
	.features={
		.translatable=true,
	},
};

REGISTER_DRIVER(rockchip_usb2phy_driver);

/* SPDX-License-Identifier: GPL-2.0-or-later */

#include"samsung-dcphy.h"

static const samsung_dcphy_drive rk3576_drive={
	.clk_up=3,
	.clk_down=3,
	.data_up=14,
	.data_down=14,
};
static const samsung_dcphy_drive rk3588_drive={
	.clk_up=11,
	.clk_down=11,
	.data_up=0,
	.data_down=0,
};
static const samsung_dcphy_variant rk3576_dcphy={
	.name="RK3576",
	.drive=&rk3576_drive,
	.max_rate=2500000000ULL,
};
static const samsung_dcphy_variant rk3588_dcphy={
	.name="RK3588",
	.drive=&rk3588_drive,
	.max_rate=4500000000ULL,
};

static of_match samsung_dcphy_of_match[]={
	{"rockchip,rk3576-mipi-dcphy",&rk3576_dcphy},
	{"rockchip,rk3588-mipi-dcphy",&rk3588_dcphy},
	{NULL,NULL},
};

static driver samsung_dcphy_driver={
	.id="rockchip-samsung-dcphy",
	.name="Rockchip Samsung MIPI DCPHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(samsung_dcphy),
	.probe=samsung_dcphy_probe,
	.remove=samsung_dcphy_remove,
	.of=samsung_dcphy_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(samsung_dcphy_driver);

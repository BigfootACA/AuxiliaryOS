/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"rockchip-vop.h"

const of_match rockchip_vop_of_match[]={
	{"rockchip,rk3036-vop",&rk3036_vop_variant},
	{"rockchip,rk3126-vop",&rk3126_vop_variant},
	{"rockchip,px30-vop-big",&px30_vop_big_variant},
	{"rockchip,px30-vop-lit",&px30_vop_lit_variant},
	{"rockchip,rk3066-vop",&rk3066_vop_variant},
	{"rockchip,rk3188-vop",&rk3188_vop_variant},
	{"rockchip,rk3288-vop",&rk3288_vop_variant},
	{"rockchip,rk3368-vop",&rk3368_vop_variant},
	{"rockchip,rk3366-vop",&rk3366_vop_variant},
	{"rockchip,rk3399-vop-big",&rk3399_vop_big_variant},
	{"rockchip,rk3399-vop-lit",&rk3399_vop_lit_variant},
	{"rockchip,rk3228-vop",&rk3228_vop_variant},
	{"rockchip,rk3328-vop",&rk3328_vop_variant},
	{"rockchip,rk3506-vop",&rk3506_vop_variant},
	{"rockchip,rv1126-vop",&rv1126_vop_variant},
	{NULL,NULL},
};

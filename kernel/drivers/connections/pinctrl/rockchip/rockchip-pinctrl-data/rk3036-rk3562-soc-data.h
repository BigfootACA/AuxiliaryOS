/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3036_RK3562_SOC_DATA_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3036_RK3562_SOC_DATA_H

#include"rk3328-rk3588-registers-and-px30-rk2928-soc-data.h"

static struct rockchip_pin_bank rk3036_pin_banks[] = {
	PIN_BANK(0, 32, "gpio0"),
	PIN_BANK(1, 32, "gpio1"),
	PIN_BANK(2, 32, "gpio2"),
};

static struct rockchip_pin_ctrl rk3036_pin_ctrl = {
		.pin_banks  = rk3036_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3036_pin_banks),
		.label   = "RK3036-GPIO",
		.type   = RK2928,
		.grf_mux_offset  = 0xa8,
		.pull_calc_reg  = rk2928_calc_pull_reg_and_bit,
};

static struct rockchip_pin_bank rk3066a_pin_banks[] = {
	PIN_BANK(0, 32, "gpio0"),
	PIN_BANK(1, 32, "gpio1"),
	PIN_BANK(2, 32, "gpio2"),
	PIN_BANK(3, 32, "gpio3"),
	PIN_BANK(4, 32, "gpio4"),
	PIN_BANK(6, 16, "gpio6"),
};

static struct rockchip_pin_ctrl rk3066a_pin_ctrl = {
		.pin_banks  = rk3066a_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3066a_pin_banks),
		.label   = "RK3066a-GPIO",
		.type   = RK2928,
		.grf_mux_offset  = 0xa8,
		.pull_calc_reg  = rk2928_calc_pull_reg_and_bit,
};

static struct rockchip_pin_bank rk3066b_pin_banks[] = {
	PIN_BANK(0, 32, "gpio0"),
	PIN_BANK(1, 32, "gpio1"),
	PIN_BANK(2, 32, "gpio2"),
	PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3066b_pin_ctrl = {
		.pin_banks = rk3066b_pin_banks,
		.nr_banks = ARRAY_SIZE(rk3066b_pin_banks),
		.label  = "RK3066b-GPIO",
		.type  = RK3066B,
		.grf_mux_offset = 0x60,
};

static struct rockchip_pin_bank rk3128_pin_banks[] = {
	PIN_BANK(0, 32, "gpio0"),
	PIN_BANK(1, 32, "gpio1"),
	PIN_BANK(2, 32, "gpio2"),
	PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3128_pin_ctrl = {
		.pin_banks  = rk3128_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3128_pin_banks),
		.label   = "RK3128-GPIO",
		.type   = RK3128,
		.grf_mux_offset  = 0xa8,
		.iomux_recalced  = rk3128_mux_recalced_data,
		.niomux_recalced = ARRAY_SIZE(rk3128_mux_recalced_data),
		.iomux_routes  = rk3128_mux_route_data,
		.niomux_routes  = ARRAY_SIZE(rk3128_mux_route_data),
		.pull_calc_reg  = rk3128_calc_pull_reg_and_bit,
};

static struct rockchip_pin_bank rk3188_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS(0, 32, "gpio0", IOMUX_GPIO_ONLY, 0, 0, 0),
	PIN_BANK(1, 32, "gpio1"),
	PIN_BANK(2, 32, "gpio2"),
	PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3188_pin_ctrl = {
		.pin_banks  = rk3188_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3188_pin_banks),
		.label   = "RK3188-GPIO",
		.type   = RK3188,
		.grf_mux_offset  = 0x60,
		.iomux_routes  = rk3188_mux_route_data,
		.niomux_routes  = ARRAY_SIZE(rk3188_mux_route_data),
		.pull_calc_reg  = rk3188_calc_pull_reg_and_bit,
};

static struct rockchip_pin_bank rk3228_pin_banks[] = {
	PIN_BANK(0, 32, "gpio0"),
	PIN_BANK(1, 32, "gpio1"),
	PIN_BANK(2, 32, "gpio2"),
	PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3228_pin_ctrl = {
		.pin_banks  = rk3228_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3228_pin_banks),
		.label   = "RK3228-GPIO",
		.type   = RK3288,
		.grf_mux_offset  = 0x0,
		.iomux_routes  = rk3228_mux_route_data,
		.niomux_routes  = ARRAY_SIZE(rk3228_mux_route_data),
		.pull_calc_reg  = rk3228_calc_pull_reg_and_bit,
		.drv_calc_reg  = rk3228_calc_drv_reg_and_bit,
};

static struct rockchip_pin_bank rk3288_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS(0,24,"gpio0",IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_UNROUTED),
	PIN_BANK_IOMUX_FLAGS(1,32,"gpio1",IOMUX_UNROUTED,IOMUX_UNROUTED,IOMUX_UNROUTED,0),
	PIN_BANK_IOMUX_FLAGS(2, 32, "gpio2", 0, 0, 0, IOMUX_UNROUTED),
	PIN_BANK_IOMUX_FLAGS(3, 32, "gpio3", 0, 0, 0, IOMUX_WIDTH_4BIT),
	PIN_BANK_IOMUX_FLAGS(4,32,"gpio4",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0,0),
	PIN_BANK_IOMUX_FLAGS(5,32,"gpio5",IOMUX_UNROUTED,0,0,IOMUX_UNROUTED),
	PIN_BANK_IOMUX_FLAGS(6, 32, "gpio6", 0, 0, 0, IOMUX_UNROUTED),
	PIN_BANK_IOMUX_FLAGS(7,32,"gpio7",0,0,IOMUX_WIDTH_4BIT,IOMUX_UNROUTED),
	PIN_BANK(8, 16, "gpio8"),
};

static struct rockchip_pin_ctrl rk3288_pin_ctrl = {
		.pin_banks  = rk3288_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3288_pin_banks),
		.label   = "RK3288-GPIO",
		.type   = RK3288,
		.grf_mux_offset  = 0x0,
		.pmu_mux_offset  = 0x84,
		.iomux_routes  = rk3288_mux_route_data,
		.niomux_routes  = ARRAY_SIZE(rk3288_mux_route_data),
		.pull_calc_reg  = rk3288_calc_pull_reg_and_bit,
		.drv_calc_reg  = rk3288_calc_drv_reg_and_bit,
};

static struct rockchip_pin_bank rk3308_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS(0,32,"gpio0",IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT),
	PIN_BANK_IOMUX_FLAGS(1,32,"gpio1",IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT),
	PIN_BANK_IOMUX_FLAGS(2,32,"gpio2",IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT),
	PIN_BANK_IOMUX_FLAGS(3,32,"gpio3",IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT),
	PIN_BANK_IOMUX_FLAGS(4,32,"gpio4",IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_2BIT),
};

static struct rockchip_pin_ctrl rk3308_pin_ctrl = {
		.pin_banks  = rk3308_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3308_pin_banks),
		.label   = "RK3308-GPIO",
		.type   = RK3308,
		.grf_mux_offset  = 0x0,
		.iomux_recalced  = rk3308_mux_recalced_data,
		.niomux_recalced = ARRAY_SIZE(rk3308_mux_recalced_data),
		.iomux_routes  = rk3308_mux_route_data,
		.niomux_routes  = ARRAY_SIZE(rk3308_mux_route_data),
		.pull_calc_reg  = rk3308_calc_pull_reg_and_bit,
		.drv_calc_reg  = rk3308_calc_drv_reg_and_bit,
		.schmitt_calc_reg = rk3308_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk3328_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS(0, 32, "gpio0", 0, 0, 0, 0),
	PIN_BANK_IOMUX_FLAGS(1, 32, "gpio1", 0, 0, 0, 0),
	PIN_BANK_IOMUX_FLAGS(2,32,"gpio2",0,IOMUX_WIDTH_2BIT,IOMUX_WIDTH_3BIT,0),
	PIN_BANK_IOMUX_FLAGS(3,32,"gpio3",IOMUX_WIDTH_3BIT,IOMUX_WIDTH_3BIT,0,0),
};

static struct rockchip_pin_ctrl rk3328_pin_ctrl = {
		.pin_banks  = rk3328_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3328_pin_banks),
		.label   = "RK3328-GPIO",
		.type   = RK3328,
		.grf_mux_offset  = 0x0,
		.iomux_recalced  = rk3328_mux_recalced_data,
		.niomux_recalced = ARRAY_SIZE(rk3328_mux_recalced_data),
		.iomux_routes  = rk3328_mux_route_data,
		.niomux_routes  = ARRAY_SIZE(rk3328_mux_route_data),
		.pull_calc_reg  = rk3228_calc_pull_reg_and_bit,
		.drv_calc_reg  = rk3228_calc_drv_reg_and_bit,
		.schmitt_calc_reg = rk3328_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk3368_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS(0,32,"gpio0",IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU),
	PIN_BANK(1, 32, "gpio1"),
	PIN_BANK(2, 32, "gpio2"),
	PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk3368_pin_ctrl = {
		.pin_banks  = rk3368_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3368_pin_banks),
		.label   = "RK3368-GPIO",
		.type   = RK3368,
		.grf_mux_offset  = 0x0,
		.pmu_mux_offset  = 0x0,
		.pull_calc_reg  = rk3368_calc_pull_reg_and_bit,
		.drv_calc_reg  = rk3368_calc_drv_reg_and_bit,
};

static struct rockchip_pin_bank rk3399_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS_DRV_FLAGS_OFFSET_PULL_FLAGS(
		0,32,"gpio0",IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,
		DRV_TYPE_IO_1V8_ONLY,DRV_TYPE_IO_1V8_ONLY,DRV_TYPE_IO_DEFAULT,DRV_TYPE_IO_DEFAULT,
		0x80,0x88,-1,-1,PULL_TYPE_IO_1V8_ONLY,PULL_TYPE_IO_1V8_ONLY,PULL_TYPE_IO_DEFAULT,PULL_TYPE_IO_DEFAULT
	),
	PIN_BANK_IOMUX_DRV_FLAGS_OFFSET(
		1,32,"gpio1",IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,
		DRV_TYPE_IO_1V8_OR_3V0,DRV_TYPE_IO_1V8_OR_3V0,DRV_TYPE_IO_1V8_OR_3V0,DRV_TYPE_IO_1V8_OR_3V0,
		0xa0,0xa8,0xb0,0xb8
	),
	PIN_BANK_DRV_FLAGS_PULL_FLAGS(
		2,32,"gpio2",DRV_TYPE_IO_1V8_OR_3V0,DRV_TYPE_IO_1V8_OR_3V0,DRV_TYPE_IO_1V8_ONLY,DRV_TYPE_IO_1V8_ONLY,
		PULL_TYPE_IO_DEFAULT,PULL_TYPE_IO_DEFAULT,PULL_TYPE_IO_1V8_ONLY,PULL_TYPE_IO_1V8_ONLY
	),
	PIN_BANK_DRV_FLAGS(3,32,"gpio3",DRV_TYPE_IO_3V3_ONLY,DRV_TYPE_IO_3V3_ONLY,DRV_TYPE_IO_3V3_ONLY,DRV_TYPE_IO_1V8_OR_3V0),
	PIN_BANK_DRV_FLAGS(4,32,"gpio4",DRV_TYPE_IO_1V8_OR_3V0,DRV_TYPE_IO_1V8_3V0_AUTO,DRV_TYPE_IO_1V8_OR_3V0,DRV_TYPE_IO_1V8_OR_3V0),
};

static struct rockchip_pin_ctrl rk3399_pin_ctrl = {
		.pin_banks  = rk3399_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk3399_pin_banks),
		.label   = "RK3399-GPIO",
		.type   = RK3399,
		.grf_mux_offset  = 0xe000,
		.pmu_mux_offset  = 0x0,
		.grf_drv_offset  = 0xe100,
		.pmu_drv_offset  = 0x80,
		.iomux_routes  = rk3399_mux_route_data,
		.niomux_routes  = ARRAY_SIZE(rk3399_mux_route_data),
		.pull_calc_reg  = rk3399_calc_pull_reg_and_bit,
		.drv_calc_reg  = rk3399_calc_drv_reg_and_bit,
};

static struct rockchip_pin_bank rk3506_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS_PULL_FLAGS(
		0,32,"gpio0",IOMUX_WIDTH_4BIT|IOMUX_SOURCE_PMU,IOMUX_WIDTH_4BIT|IOMUX_SOURCE_PMU,
		IOMUX_WIDTH_4BIT|IOMUX_SOURCE_PMU,IOMUX_WIDTH_2BIT|IOMUX_SOURCE_PMU,0x0,0x8,0x10,0x830,
		DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_2_BIT,0,0,0,1
	),
	PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS(
		1,32,"gpio1",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x20,0x28,0x30,0x38,
		DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT
	),
	PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS(
		2,32,"gpio2",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x40,0x48,0x50,0x58,
		DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT
	),
	PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS(
		3,32,"gpio3",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x60,0x68,0x70,0x78,
		DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT
	),
	PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS_PULL_FLAGS(
		4,32,"gpio4",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x80,0x88,0x90,0x98,
		DRV_TYPE_IO_LEVEL_2_BIT,DRV_TYPE_IO_LEVEL_2_BIT,DRV_TYPE_IO_LEVEL_2_BIT,DRV_TYPE_IO_LEVEL_2_BIT,1,1,1,1
	),
};

static struct rockchip_pin_ctrl rk3506_pin_ctrl  = {
	.pin_banks  = rk3506_pin_banks,
	.nr_banks  = ARRAY_SIZE(rk3506_pin_banks),
	.label   = "RK3506-GPIO",
	.type   = RK3506,
	.pull_calc_reg  = rk3506_calc_pull_reg_and_bit,
	.drv_calc_reg  = rk3506_calc_drv_reg_and_bit,
	.schmitt_calc_reg = rk3506_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk3528_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS_OFFSET(0,32,"gpio0",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0,0,0,0),
	PIN_BANK_IOMUX_FLAGS_OFFSET(1,32,"gpio1",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x20020,0x20028,0x20030,0x20038),
	PIN_BANK_IOMUX_FLAGS_OFFSET(2,32,"gpio2",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x30040,0,0,0),
	PIN_BANK_IOMUX_FLAGS_OFFSET(3,32,"gpio3",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x20060,0x20068,0x20070,0),
	PIN_BANK_IOMUX_FLAGS_OFFSET(4,32,"gpio4",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x10080,0x10088,0x10090,0x10098),
};

static struct rockchip_pin_ctrl rk3528_pin_ctrl = {
	.pin_banks  = rk3528_pin_banks,
	.nr_banks  = ARRAY_SIZE(rk3528_pin_banks),
	.label   = "RK3528-GPIO",
	.type   = RK3528,
	.pull_calc_reg  = rk3528_calc_pull_reg_and_bit,
	.drv_calc_reg  = rk3528_calc_drv_reg_and_bit,
	.schmitt_calc_reg = rk3528_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk3562_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS_OFFSET(0,32,"gpio0",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x20000,0x20008,0x20010,0x20018),
	PIN_BANK_IOMUX_FLAGS_OFFSET(1,32,"gpio1",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0,0x08,0x10,0x18),
	PIN_BANK_IOMUX_FLAGS_OFFSET(2,32,"gpio2",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x20,0,0,0),
	PIN_BANK_IOMUX_FLAGS_OFFSET(3,32,"gpio3",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x10040,0x10048,0x10050,0x10058),
	PIN_BANK_IOMUX_FLAGS_OFFSET(4,16,"gpio4",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0,0,0x10060,0x10068,0,0),
};

#endif

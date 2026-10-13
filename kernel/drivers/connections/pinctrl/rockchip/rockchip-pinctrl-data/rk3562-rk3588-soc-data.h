/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3562_RK3588_SOC_DATA_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3562_RK3588_SOC_DATA_H

#include"rk3036-rk3562-soc-data.h"

static struct rockchip_pin_ctrl rk3562_pin_ctrl  = {
	.pin_banks  = rk3562_pin_banks,
	.nr_banks  = ARRAY_SIZE(rk3562_pin_banks),
	.label   = "RK3562-GPIO",
	.type   = RK3562,
	.pull_calc_reg  = rk3562_calc_pull_reg_and_bit,
	.drv_calc_reg  = rk3562_calc_drv_reg_and_bit,
	.schmitt_calc_reg = rk3562_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk3568_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS(
		0,32,"gpio0",IOMUX_SOURCE_PMU|IOMUX_WIDTH_4BIT,IOMUX_SOURCE_PMU|IOMUX_WIDTH_4BIT,
		IOMUX_SOURCE_PMU|IOMUX_WIDTH_4BIT,IOMUX_SOURCE_PMU|IOMUX_WIDTH_4BIT
	),
	PIN_BANK_IOMUX_FLAGS(1,32,"gpio1",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT),
	PIN_BANK_IOMUX_FLAGS(2,32,"gpio2",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT),
	PIN_BANK_IOMUX_FLAGS(3,32,"gpio3",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT),
	PIN_BANK_IOMUX_FLAGS(4,32,"gpio4",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT),
};

static struct rockchip_pin_ctrl rk3568_pin_ctrl = {
	.pin_banks  = rk3568_pin_banks,
	.nr_banks  = ARRAY_SIZE(rk3568_pin_banks),
	.label   = "RK3568-GPIO",
	.type   = RK3568,
	.grf_mux_offset  = 0x0,
	.pmu_mux_offset  = 0x0,
	.grf_drv_offset  = 0x0200,
	.pmu_drv_offset  = 0x0070,
	.iomux_routes  = rk3568_mux_route_data,
	.niomux_routes  = ARRAY_SIZE(rk3568_mux_route_data),
	.pull_calc_reg  = rk3568_calc_pull_reg_and_bit,
	.drv_calc_reg  = rk3568_calc_drv_reg_and_bit,
	.schmitt_calc_reg = rk3568_calc_schmitt_reg_and_bit,
};

#define RK3576_PIN_BANK(ID,LABEL,OFFSET0,OFFSET1,OFFSET2,OFFSET3) \
	PIN_BANK_IOMUX_FLAGS_OFFSET_PULL_FLAGS( \
		ID,32,LABEL,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT, \
		OFFSET0,OFFSET1,OFFSET2,OFFSET3, \
		PULL_TYPE_IO_1V8_ONLY,PULL_TYPE_IO_1V8_ONLY,PULL_TYPE_IO_1V8_ONLY,PULL_TYPE_IO_1V8_ONLY \
	)

static struct rockchip_pin_bank rk3576_pin_banks[] = {
	RK3576_PIN_BANK(0, "gpio0", 0, 0x8, 0x2004, 0x200C),
	RK3576_PIN_BANK(1, "gpio1", 0x4020, 0x4028, 0x4030, 0x4038),
	RK3576_PIN_BANK(2, "gpio2", 0x4040, 0x4048, 0x4050, 0x4058),
	RK3576_PIN_BANK(3, "gpio3", 0x4060, 0x4068, 0x4070, 0x4078),
	RK3576_PIN_BANK(4, "gpio4", 0x4080, 0x4088, 0xA390, 0xB398),
};

static struct rockchip_pin_ctrl rk3576_pin_ctrl  = {
	.pin_banks  = rk3576_pin_banks,
	.nr_banks  = ARRAY_SIZE(rk3576_pin_banks),
	.label   = "RK3576-GPIO",
	.type   = RK3576,
	.pull_calc_reg  = rk3576_calc_pull_reg_and_bit,
	.drv_calc_reg  = rk3576_calc_drv_reg_and_bit,
	.schmitt_calc_reg = rk3576_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk3588_pin_banks[] = {
	RK3588_PIN_BANK_FLAGS(0,32,"gpio0",IOMUX_WIDTH_4BIT,PULL_TYPE_IO_1V8_ONLY),
	RK3588_PIN_BANK_FLAGS(1,32,"gpio1",IOMUX_WIDTH_4BIT,PULL_TYPE_IO_1V8_ONLY),
	RK3588_PIN_BANK_FLAGS(2,32,"gpio2",IOMUX_WIDTH_4BIT,PULL_TYPE_IO_1V8_ONLY),
	RK3588_PIN_BANK_FLAGS(3,32,"gpio3",IOMUX_WIDTH_4BIT,PULL_TYPE_IO_1V8_ONLY),
	RK3588_PIN_BANK_FLAGS(4,32,"gpio4",IOMUX_WIDTH_4BIT,PULL_TYPE_IO_1V8_ONLY),
};

static struct rockchip_pin_ctrl rk3588_pin_ctrl = {
	.pin_banks  = rk3588_pin_banks,
	.nr_banks  = ARRAY_SIZE(rk3588_pin_banks),
	.label   = "RK3588-GPIO",
	.type   = RK3588,
	.pull_calc_reg  = rk3588_calc_pull_reg_and_bit,
	.drv_calc_reg  = rk3588_calc_drv_reg_and_bit,
	.schmitt_calc_reg = rk3588_calc_schmitt_reg_and_bit,
};

#endif

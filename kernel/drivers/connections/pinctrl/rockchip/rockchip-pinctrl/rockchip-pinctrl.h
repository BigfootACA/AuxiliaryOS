/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_ROCKCHIP_PINCTRL_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_ROCKCHIP_PINCTRL_H

#define TAG "pinctrl-rockchip"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/regmap.h>
#include<platform.h>

#define GENMASK(h,l) ((UINT32_MAX<<(l))&(UINT32_MAX>>(31U-(unsigned)(h))))

#define RK_PA0 0
#define RK_PA1 1
#define RK_PA2 2
#define RK_PA3 3
#define RK_PA4 4
#define RK_PA5 5
#define RK_PA6 6
#define RK_PA7 7
#define RK_PB0 8
#define RK_PB1 9
#define RK_PB2 10
#define RK_PB3 11
#define RK_PB4 12
#define RK_PB5 13
#define RK_PB6 14
#define RK_PB7 15
#define RK_PC0 16
#define RK_PC1 17
#define RK_PC2 18
#define RK_PC3 19
#define RK_PC4 20
#define RK_PC5 21
#define RK_PC6 22
#define RK_PC7 23
#define RK_PD0 24
#define RK_PD1 25
#define RK_PD2 26
#define RK_PD3 27
#define RK_PD4 28
#define RK_PD5 29
#define RK_PD6 30
#define RK_PD7 31

#define IOMUX_GPIO_ONLY BIT(0)
#define IOMUX_WIDTH_4BIT BIT(1)
#define IOMUX_SOURCE_PMU BIT(2)
#define IOMUX_UNROUTED BIT(3)
#define IOMUX_WIDTH_3BIT BIT(4)
#define IOMUX_WIDTH_2BIT BIT(5)
#define IOMUX_L_SOURCE_PMU BIT(6)

enum rockchip_pinctrl_type{
	PX30,
	RV1103B,
	RV1108,
	RV1126,
	RK2928,
	RK3066B,
	RK3128,
	RK3188,
	RK3288,
	RK3308,
	RK3328,
	RK3368,
	RK3399,
	RK3506,
	RK3528,
	RK3562,
	RK3568,
	RK3576,
	RK3588,
};

enum rockchip_pin_drv_type{
	DRV_TYPE_IO_DEFAULT=0,
	DRV_TYPE_IO_1V8_OR_3V0,
	DRV_TYPE_IO_1V8_ONLY,
	DRV_TYPE_IO_1V8_3V0_AUTO,
	DRV_TYPE_IO_3V3_ONLY,
	DRV_TYPE_IO_LEVEL_2_BIT,
	DRV_TYPE_IO_LEVEL_8_BIT,
	DRV_TYPE_MAX,
};

enum rockchip_pin_pull_type{
	PULL_TYPE_IO_DEFAULT=0,
	PULL_TYPE_IO_1V8_ONLY,
	PULL_TYPE_MAX,
};

enum rockchip_mux_route_location{
	ROCKCHIP_ROUTE_SAME=0,
	ROCKCHIP_ROUTE_PMU,
	ROCKCHIP_ROUTE_GRF,
};

enum rk_pull_config{
	RK_PULL_DISABLE=0,
	RK_PULL_UP,
	RK_PULL_DOWN,
	RK_PULL_BUS_HOLD,
	RK_PULL_PIN_DEFAULT,
};

struct rockchip_iomux{
	int type;
	int offset;
};

struct rockchip_drv{
	enum rockchip_pin_drv_type drv_type;
	int offset;
};

struct rockchip_pinctrl;

struct rockchip_pin_bank{
	regmap*regmap_pull;
	uint32_t pin_base;
	uint8_t nr_pins;
	const char*name;
	uint8_t bank_num;
	struct rockchip_iomux iomux[4];
	struct rockchip_drv drv[4];
	enum rockchip_pin_pull_type pull_type[4];
	struct rockchip_pinctrl*drvdata;
	uint32_t recalced_mask;
	uint32_t route_mask;
};

struct rockchip_mux_recalced_data{
	uint8_t num;
	uint8_t pin;
	uint32_t reg;
	uint8_t bit;
	uint8_t mask;
};

struct rockchip_mux_route_data{
	uint8_t bank_num;
	uint8_t pin;
	uint8_t func;
	enum rockchip_mux_route_location route_location;
	uint32_t route_offset;
	uint32_t route_val;
};

struct rockchip_pin_ctrl{
	struct rockchip_pin_bank*pin_banks;
	uint32_t nr_banks;
	uint32_t nr_pins;
	const char*label;
	enum rockchip_pinctrl_type type;
	int grf_mux_offset;
	int pmu_mux_offset;
	int grf_drv_offset;
	int pmu_drv_offset;
	struct rockchip_mux_recalced_data*iomux_recalced;
	uint32_t niomux_recalced;
	struct rockchip_mux_route_data*iomux_routes;
	uint32_t niomux_routes;
	int(*pull_calc_reg)(struct rockchip_pin_bank*,int,regmap**,int*,uint8_t*);
	int(*drv_calc_reg)(struct rockchip_pin_bank*,int,regmap**,int*,uint8_t*);
	int(*schmitt_calc_reg)(struct rockchip_pin_bank*,int,regmap**,int*,uint8_t*);
};

struct rockchip_pinctrl{
	regmap*regmap_base;
	regmap*regmap_pull;
	regmap*regmap_pmu;
	regmap*regmap_ioc1;
	regmap*owned_base;
	regmap*owned_pull;
	device pull_map_owner;
	device*dev;
	struct rockchip_pin_ctrl*ctrl;
	pinctrl_dev*pctldev;
	pinctrl_desc desc;
	pinctrl_pin_desc*pins;
	char(*pin_names)[20];
};

extern struct rockchip_pin_bank*rk_bank_by_num(struct rockchip_pinctrl*info,unsigned number);
extern struct rockchip_pin_bank*rk_bank_by_pin(struct rockchip_pinctrl*info,unsigned pin);
extern int rk_validate_mux(struct rockchip_pin_bank*bank,unsigned pin,unsigned mux);
extern int rk_set_mux(struct rockchip_pin_bank*bank,unsigned pin,unsigned mux);
extern bool rk_pull_supported(struct rockchip_pin_ctrl*ctrl,enum rk_pull_config pull);
extern int rk_set_pull(struct rockchip_pin_bank*bank,unsigned pin,enum rk_pull_config pull);
extern bool rk_drive_argument_valid(struct rockchip_pin_bank*bank,unsigned pin,uint32_t strength);
extern int rk_set_drive(struct rockchip_pin_bank*bank,unsigned pin,uint32_t strength);
extern int rk_set_schmitt(struct rockchip_pin_bank*bank,unsigned pin,bool enable);
#endif

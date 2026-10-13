/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3328_RK3588_REGISTERS_AND_PX30_RK2928_SOC_DATA_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3328_RK3588_REGISTERS_AND_PX30_RK2928_SOC_DATA_H

#include"rk3528-rk3576-registers.h"

#define RK3576_SMT_BITS_PER_PIN  1
#define RK3576_SMT_PINS_PER_REG  8
#define RK3576_SMT_GPIO0_AL_OFFSET 0x30
#define RK3576_SMT_GPIO0_BH_OFFSET 0x2040
#define RK3576_SMT_GPIO1_OFFSET  0x6210
#define RK3576_SMT_GPIO2_OFFSET  0x6220
#define RK3576_SMT_GPIO3_OFFSET  0x6230
#define RK3576_SMT_GPIO4_AL_OFFSET 0x6240
#define RK3576_SMT_GPIO4_CL_OFFSET 0xA248
#define RK3576_SMT_GPIO4_DL_OFFSET 0xB24C

static int rk3576_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;

	if (bank->bank_num == 0 && pin_num < 12)
		*reg = RK3576_SMT_GPIO0_AL_OFFSET;
	else if (bank->bank_num == 0)
		*reg = RK3576_SMT_GPIO0_BH_OFFSET - 0x4;
	else if (bank->bank_num == 1)
		*reg = RK3576_SMT_GPIO1_OFFSET;
	else if (bank->bank_num == 2)
		*reg = RK3576_SMT_GPIO2_OFFSET;
	else if (bank->bank_num == 3)
		*reg = RK3576_SMT_GPIO3_OFFSET;
	else if (bank->bank_num == 4 && pin_num < 16)
		*reg = RK3576_SMT_GPIO4_AL_OFFSET;
	else if (bank->bank_num == 4 && pin_num < 24)
		*reg = RK3576_SMT_GPIO4_CL_OFFSET - 0x8;
	else if (bank->bank_num == 4)
		*reg = RK3576_SMT_GPIO4_DL_OFFSET - 0xc;
	else
		dev_err(info->dev, "unsupported bank_num %d\n", bank->bank_num);

	*reg += ((pin_num / RK3576_SMT_PINS_PER_REG) * 4);
	*bit = pin_num % RK3576_SMT_PINS_PER_REG;
	*bit *= RK3576_SMT_BITS_PER_PIN;

	return 0;
}

#define RK3588_PMU1_IOC_REG  (0x0000)
#define RK3588_PMU2_IOC_REG  (0x4000)
#define RK3588_BUS_IOC_REG  (0x8000)
#define RK3588_VCCIO1_4_IOC_REG  (0x9000)
#define RK3588_VCCIO3_5_IOC_REG  (0xA000)
#define RK3588_VCCIO2_IOC_REG  (0xB000)
#define RK3588_VCCIO6_IOC_REG  (0xC000)
#define RK3588_EMMC_IOC_REG  (0xD000)

static const u32 rk3588_ds_regs[][2] = {
	{RK_GPIO0_A0, RK3588_PMU1_IOC_REG + 0x0010},
	{RK_GPIO0_A4, RK3588_PMU1_IOC_REG + 0x0014},
	{RK_GPIO0_B0, RK3588_PMU1_IOC_REG + 0x0018},
	{RK_GPIO0_B4, RK3588_PMU2_IOC_REG + 0x0014},
	{RK_GPIO0_C0, RK3588_PMU2_IOC_REG + 0x0018},
	{RK_GPIO0_C4, RK3588_PMU2_IOC_REG + 0x001C},
	{RK_GPIO0_D0, RK3588_PMU2_IOC_REG + 0x0020},
	{RK_GPIO0_D4, RK3588_PMU2_IOC_REG + 0x0024},
	{RK_GPIO1_A0, RK3588_VCCIO1_4_IOC_REG + 0x0020},
	{RK_GPIO1_A4, RK3588_VCCIO1_4_IOC_REG + 0x0024},
	{RK_GPIO1_B0, RK3588_VCCIO1_4_IOC_REG + 0x0028},
	{RK_GPIO1_B4, RK3588_VCCIO1_4_IOC_REG + 0x002C},
	{RK_GPIO1_C0, RK3588_VCCIO1_4_IOC_REG + 0x0030},
	{RK_GPIO1_C4, RK3588_VCCIO1_4_IOC_REG + 0x0034},
	{RK_GPIO1_D0, RK3588_VCCIO1_4_IOC_REG + 0x0038},
	{RK_GPIO1_D4, RK3588_VCCIO1_4_IOC_REG + 0x003C},
	{RK_GPIO2_A0, RK3588_EMMC_IOC_REG + 0x0040},
	{RK_GPIO2_A4, RK3588_VCCIO3_5_IOC_REG + 0x0044},
	{RK_GPIO2_B0, RK3588_VCCIO3_5_IOC_REG + 0x0048},
	{RK_GPIO2_B4, RK3588_VCCIO3_5_IOC_REG + 0x004C},
	{RK_GPIO2_C0, RK3588_VCCIO3_5_IOC_REG + 0x0050},
	{RK_GPIO2_C4, RK3588_VCCIO3_5_IOC_REG + 0x0054},
	{RK_GPIO2_D0, RK3588_EMMC_IOC_REG + 0x0058},
	{RK_GPIO2_D4, RK3588_EMMC_IOC_REG + 0x005C},
	{RK_GPIO3_A0, RK3588_VCCIO3_5_IOC_REG + 0x0060},
	{RK_GPIO3_A4, RK3588_VCCIO3_5_IOC_REG + 0x0064},
	{RK_GPIO3_B0, RK3588_VCCIO3_5_IOC_REG + 0x0068},
	{RK_GPIO3_B4, RK3588_VCCIO3_5_IOC_REG + 0x006C},
	{RK_GPIO3_C0, RK3588_VCCIO3_5_IOC_REG + 0x0070},
	{RK_GPIO3_C4, RK3588_VCCIO3_5_IOC_REG + 0x0074},
	{RK_GPIO3_D0, RK3588_VCCIO3_5_IOC_REG + 0x0078},
	{RK_GPIO3_D4, RK3588_VCCIO3_5_IOC_REG + 0x007C},
	{RK_GPIO4_A0, RK3588_VCCIO6_IOC_REG + 0x0080},
	{RK_GPIO4_A4, RK3588_VCCIO6_IOC_REG + 0x0084},
	{RK_GPIO4_B0, RK3588_VCCIO6_IOC_REG + 0x0088},
	{RK_GPIO4_B4, RK3588_VCCIO6_IOC_REG + 0x008C},
	{RK_GPIO4_C0, RK3588_VCCIO6_IOC_REG + 0x0090},
	{RK_GPIO4_C2, RK3588_VCCIO3_5_IOC_REG + 0x0090},
	{RK_GPIO4_C4, RK3588_VCCIO3_5_IOC_REG + 0x0094},
	{RK_GPIO4_D0, RK3588_VCCIO2_IOC_REG + 0x0098},
	{RK_GPIO4_D4, RK3588_VCCIO2_IOC_REG + 0x009C},
};

static const u32 rk3588_p_regs[][2] = {
	{RK_GPIO0_A0, RK3588_PMU1_IOC_REG + 0x0020},
	{RK_GPIO0_B0, RK3588_PMU1_IOC_REG + 0x0024},
	{RK_GPIO0_B5, RK3588_PMU2_IOC_REG + 0x0028},
	{RK_GPIO0_C0, RK3588_PMU2_IOC_REG + 0x002C},
	{RK_GPIO0_D0, RK3588_PMU2_IOC_REG + 0x0030},
	{RK_GPIO1_A0, RK3588_VCCIO1_4_IOC_REG + 0x0110},
	{RK_GPIO1_B0, RK3588_VCCIO1_4_IOC_REG + 0x0114},
	{RK_GPIO1_C0, RK3588_VCCIO1_4_IOC_REG + 0x0118},
	{RK_GPIO1_D0, RK3588_VCCIO1_4_IOC_REG + 0x011C},
	{RK_GPIO2_A0, RK3588_EMMC_IOC_REG + 0x0120},
	{RK_GPIO2_A6, RK3588_VCCIO3_5_IOC_REG + 0x0120},
	{RK_GPIO2_B0, RK3588_VCCIO3_5_IOC_REG + 0x0124},
	{RK_GPIO2_C0, RK3588_VCCIO3_5_IOC_REG + 0x0128},
	{RK_GPIO2_D0, RK3588_EMMC_IOC_REG + 0x012C},
	{RK_GPIO3_A0, RK3588_VCCIO3_5_IOC_REG + 0x0130},
	{RK_GPIO3_B0, RK3588_VCCIO3_5_IOC_REG + 0x0134},
	{RK_GPIO3_C0, RK3588_VCCIO3_5_IOC_REG + 0x0138},
	{RK_GPIO3_D0, RK3588_VCCIO3_5_IOC_REG + 0x013C},
	{RK_GPIO4_A0, RK3588_VCCIO6_IOC_REG + 0x0140},
	{RK_GPIO4_B0, RK3588_VCCIO6_IOC_REG + 0x0144},
	{RK_GPIO4_C0, RK3588_VCCIO6_IOC_REG + 0x0148},
	{RK_GPIO4_C2, RK3588_VCCIO3_5_IOC_REG + 0x0148},
	{RK_GPIO4_D0, RK3588_VCCIO2_IOC_REG + 0x014C},
};

static const u32 rk3588_smt_regs[][2] = {
	{RK_GPIO0_A0, RK3588_PMU1_IOC_REG + 0x0030},
	{RK_GPIO0_B0, RK3588_PMU1_IOC_REG + 0x0034},
	{RK_GPIO0_B5, RK3588_PMU2_IOC_REG + 0x0040},
	{RK_GPIO0_C0, RK3588_PMU2_IOC_REG + 0x0044},
	{RK_GPIO0_D0, RK3588_PMU2_IOC_REG + 0x0048},
	{RK_GPIO1_A0, RK3588_VCCIO1_4_IOC_REG + 0x0210},
	{RK_GPIO1_B0, RK3588_VCCIO1_4_IOC_REG + 0x0214},
	{RK_GPIO1_C0, RK3588_VCCIO1_4_IOC_REG + 0x0218},
	{RK_GPIO1_D0, RK3588_VCCIO1_4_IOC_REG + 0x021C},
	{RK_GPIO2_A0, RK3588_EMMC_IOC_REG + 0x0220},
	{RK_GPIO2_A6, RK3588_VCCIO3_5_IOC_REG + 0x0220},
	{RK_GPIO2_B0, RK3588_VCCIO3_5_IOC_REG + 0x0224},
	{RK_GPIO2_C0, RK3588_VCCIO3_5_IOC_REG + 0x0228},
	{RK_GPIO2_D0, RK3588_EMMC_IOC_REG + 0x022C},
	{RK_GPIO3_A0, RK3588_VCCIO3_5_IOC_REG + 0x0230},
	{RK_GPIO3_B0, RK3588_VCCIO3_5_IOC_REG + 0x0234},
	{RK_GPIO3_C0, RK3588_VCCIO3_5_IOC_REG + 0x0238},
	{RK_GPIO3_D0, RK3588_VCCIO3_5_IOC_REG + 0x023C},
	{RK_GPIO4_A0, RK3588_VCCIO6_IOC_REG + 0x0240},
	{RK_GPIO4_B0, RK3588_VCCIO6_IOC_REG + 0x0244},
	{RK_GPIO4_C0, RK3588_VCCIO6_IOC_REG + 0x0248},
	{RK_GPIO4_C2, RK3588_VCCIO3_5_IOC_REG + 0x0248},
	{RK_GPIO4_D0, RK3588_VCCIO2_IOC_REG + 0x024C},
};

#define RK3588_PULL_BITS_PER_PIN  2
#define RK3588_PULL_PINS_PER_REG  8

static int rk3588_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	u8 bank_num = bank->bank_num;
	u32 pin = bank_num * 32 + pin_num;
	int i;

	for (i = ARRAY_SIZE(rk3588_p_regs) - 1; i >= 0; i--) {
		if (pin >= rk3588_p_regs[i][0]) {
			*reg = rk3588_p_regs[i][1];
			*regmap = info->regmap_base;
			*bit = pin_num % RK3588_PULL_PINS_PER_REG;
			*bit *= RK3588_PULL_BITS_PER_PIN;
			return 0;
		}
	}

	return EINVAL;
}

#define RK3588_DRV_BITS_PER_PIN  4
#define RK3588_DRV_PINS_PER_REG  4

static int rk3588_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	u8 bank_num = bank->bank_num;
	u32 pin = bank_num * 32 + pin_num;
	int i;

	for (i = ARRAY_SIZE(rk3588_ds_regs) - 1; i >= 0; i--) {
		if (pin >= rk3588_ds_regs[i][0]) {
			*reg = rk3588_ds_regs[i][1];
			*regmap = info->regmap_base;
			*bit = pin_num % RK3588_DRV_PINS_PER_REG;
			*bit *= RK3588_DRV_BITS_PER_PIN;
			return 0;
		}
	}

	return EINVAL;
}

#define RK3588_SMT_BITS_PER_PIN  1
#define RK3588_SMT_PINS_PER_REG  8

static int rk3588_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	u8 bank_num = bank->bank_num;
	u32 pin = bank_num * 32 + pin_num;
	int i;

	for (i = ARRAY_SIZE(rk3588_smt_regs) - 1; i >= 0; i--) {
		if (pin >= rk3588_smt_regs[i][0]) {
			*reg = rk3588_smt_regs[i][1];
			*regmap = info->regmap_base;
			*bit = pin_num % RK3588_SMT_PINS_PER_REG;
			*bit *= RK3588_SMT_BITS_PER_PIN;
			return 0;
		}
	}

	return EINVAL;
}

#define RK3328_SCHMITT_BITS_PER_PIN  1
#define RK3328_SCHMITT_PINS_PER_REG  16
#define RK3328_SCHMITT_BANK_STRIDE  8
#define RK3328_SCHMITT_GRF_OFFSET  0x380

static int rk3328_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	*reg = RK3328_SCHMITT_GRF_OFFSET;

	*reg += bank->bank_num * RK3328_SCHMITT_BANK_STRIDE;
	*reg += ((pin_num / RK3328_SCHMITT_PINS_PER_REG) * 4);
	*bit = pin_num % RK3328_SCHMITT_PINS_PER_REG;

	return 0;
}

#define RK3568_SCHMITT_BITS_PER_PIN  2
#define RK3568_SCHMITT_PINS_PER_REG  8
#define RK3568_SCHMITT_BANK_STRIDE  0x10
#define RK3568_SCHMITT_GRF_OFFSET  0xc0
#define RK3568_SCHMITT_PMUGRF_OFFSET  0x30

static int rk3568_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RK3568_SCHMITT_PMUGRF_OFFSET;
	} else {
		*regmap = info->regmap_base;
		*reg = RK3568_SCHMITT_GRF_OFFSET;
		*reg += (bank->bank_num - 1) * RK3568_SCHMITT_BANK_STRIDE;
	}

	*reg += ((pin_num / RK3568_SCHMITT_PINS_PER_REG) * 4);
	*bit = pin_num % RK3568_SCHMITT_PINS_PER_REG;
	*bit *= RK3568_SCHMITT_BITS_PER_PIN;

	return 0;
}

static struct rockchip_pin_bank px30_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS(0,32,"gpio0",IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU),
	PIN_BANK_IOMUX_FLAGS(1,32,"gpio1",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT),
	PIN_BANK_IOMUX_FLAGS(2,32,"gpio2",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT),
	PIN_BANK_IOMUX_FLAGS(3,32,"gpio3",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT),
};

static struct rockchip_pin_ctrl px30_pin_ctrl = {
		.pin_banks  = px30_pin_banks,
		.nr_banks  = ARRAY_SIZE(px30_pin_banks),
		.label   = "PX30-GPIO",
		.type   = PX30,
		.grf_mux_offset  = 0x0,
		.pmu_mux_offset  = 0x0,
		.iomux_routes  = px30_mux_route_data,
		.niomux_routes  = ARRAY_SIZE(px30_mux_route_data),
		.pull_calc_reg  = px30_calc_pull_reg_and_bit,
		.drv_calc_reg  = px30_calc_drv_reg_and_bit,
		.schmitt_calc_reg = px30_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rv1103b_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS(
		0,32,"gpio0",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,
		0x40000,0x50008,0x50010,0x50018,
		DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT
	),
	PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS(
		1,32,"gpio1",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,
		0x20,0x10028,0x10030,0x10038,
		DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT
	),
	PIN_BANK_IOMUX_FLAGS_OFFSET_DRV_FLAGS(
		2,32,"gpio2",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,
		0x30040,0x30048,0x30050,0x30058,
		DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT,DRV_TYPE_IO_LEVEL_8_BIT
	),
};

static struct rockchip_pin_ctrl rv1103b_pin_ctrl  = {
	.pin_banks  = rv1103b_pin_banks,
	.nr_banks  = ARRAY_SIZE(rv1103b_pin_banks),
	.label   = "RV1103B-GPIO",
	.type   = RV1103B,
	.iomux_recalced  = rv1103b_mux_recalced_data,
	.niomux_recalced = ARRAY_SIZE(rv1103b_mux_recalced_data),
	.pull_calc_reg  = rv1103b_calc_pull_reg_and_bit,
	.drv_calc_reg  = rv1103b_calc_drv_reg_and_bit,
	.schmitt_calc_reg = rv1103b_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rv1108_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS(0,32,"gpio0",IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU,IOMUX_SOURCE_PMU),
	PIN_BANK_IOMUX_FLAGS(1, 32, "gpio1", 0, 0, 0, 0),
	PIN_BANK_IOMUX_FLAGS(2, 32, "gpio2", 0, 0, 0, 0),
	PIN_BANK_IOMUX_FLAGS(3, 32, "gpio3", 0, 0, 0, 0),
};

static struct rockchip_pin_ctrl rv1108_pin_ctrl = {
	.pin_banks  = rv1108_pin_banks,
	.nr_banks  = ARRAY_SIZE(rv1108_pin_banks),
	.label   = "RV1108-GPIO",
	.type   = RV1108,
	.grf_mux_offset  = 0x10,
	.pmu_mux_offset  = 0x0,
	.iomux_recalced  = rv1108_mux_recalced_data,
	.niomux_recalced = ARRAY_SIZE(rv1108_mux_recalced_data),
	.pull_calc_reg  = rv1108_calc_pull_reg_and_bit,
	.drv_calc_reg  = rv1108_calc_drv_reg_and_bit,
	.schmitt_calc_reg = rv1108_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rv1126_pin_banks[] = {
	PIN_BANK_IOMUX_FLAGS(0,32,"gpio0",IOMUX_WIDTH_4BIT|IOMUX_SOURCE_PMU,IOMUX_WIDTH_4BIT|IOMUX_SOURCE_PMU,IOMUX_WIDTH_4BIT|IOMUX_L_SOURCE_PMU,IOMUX_WIDTH_4BIT),
	PIN_BANK_IOMUX_FLAGS_OFFSET(1,32,"gpio1",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,0x10010,0x10018,0x10020,0x10028),
	PIN_BANK_IOMUX_FLAGS(2,32,"gpio2",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT),
	PIN_BANK_IOMUX_FLAGS(3,32,"gpio3",IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT,IOMUX_WIDTH_4BIT),
	PIN_BANK_IOMUX_FLAGS(4,2,"gpio4",IOMUX_WIDTH_4BIT,0,0,0),
};

static struct rockchip_pin_ctrl rv1126_pin_ctrl = {
	.pin_banks  = rv1126_pin_banks,
	.nr_banks  = ARRAY_SIZE(rv1126_pin_banks),
	.label   = "RV1126-GPIO",
	.type   = RV1126,
	.grf_mux_offset  = 0x10004, /* mux offset from GPIO0_D0 */
	.pmu_mux_offset  = 0x0,
	.iomux_routes  = rv1126_mux_route_data,
	.niomux_routes  = ARRAY_SIZE(rv1126_mux_route_data),
	.iomux_recalced  = rv1126_mux_recalced_data,
	.niomux_recalced = ARRAY_SIZE(rv1126_mux_recalced_data),
	.pull_calc_reg  = rv1126_calc_pull_reg_and_bit,
	.drv_calc_reg  = rv1126_calc_drv_reg_and_bit,
	.schmitt_calc_reg = rv1126_calc_schmitt_reg_and_bit,
};

static struct rockchip_pin_bank rk2928_pin_banks[] = {
	PIN_BANK(0, 32, "gpio0"),
	PIN_BANK(1, 32, "gpio1"),
	PIN_BANK(2, 32, "gpio2"),
	PIN_BANK(3, 32, "gpio3"),
};

static struct rockchip_pin_ctrl rk2928_pin_ctrl = {
		.pin_banks  = rk2928_pin_banks,
		.nr_banks  = ARRAY_SIZE(rk2928_pin_banks),
		.label   = "RK2928-GPIO",
		.type   = RK2928,
		.grf_mux_offset  = 0xa8,
		.pull_calc_reg  = rk2928_calc_pull_reg_and_bit,
};

#endif

/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3528_RK3576_REGISTERS_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3528_RK3576_REGISTERS_H

#include"rk3228-rk3506-registers.h"

#define RK3528_DRV_BITS_PER_PIN  8
#define RK3528_DRV_PINS_PER_REG  2
#define RK3528_DRV_GPIO0_OFFSET  0x100
#define RK3528_DRV_GPIO1_OFFSET  0x20120
#define RK3528_DRV_GPIO2_OFFSET  0x30160
#define RK3528_DRV_GPIO3_OFFSET  0x20190
#define RK3528_DRV_GPIO4_OFFSET  0x101C0

static int rk3528_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;

	if (bank->bank_num == 0)
		*reg = RK3528_DRV_GPIO0_OFFSET;
	else if (bank->bank_num == 1)
		*reg = RK3528_DRV_GPIO1_OFFSET;
	else if (bank->bank_num == 2)
		*reg = RK3528_DRV_GPIO2_OFFSET;
	else if (bank->bank_num == 3)
		*reg = RK3528_DRV_GPIO3_OFFSET;
	else if (bank->bank_num == 4)
		*reg = RK3528_DRV_GPIO4_OFFSET;
	else
		dev_err(info->dev, "unsupported bank_num %d\n", bank->bank_num);

	*reg += ((pin_num / RK3528_DRV_PINS_PER_REG) * 4);
	*bit = pin_num % RK3528_DRV_PINS_PER_REG;
	*bit *= RK3528_DRV_BITS_PER_PIN;

	return 0;
}
#define RK3528_PULL_BITS_PER_PIN  2
#define RK3528_PULL_PINS_PER_REG  8
#define RK3528_PULL_GPIO0_OFFSET  0x200
#define RK3528_PULL_GPIO1_OFFSET  0x20210
#define RK3528_PULL_GPIO2_OFFSET  0x30220
#define RK3528_PULL_GPIO3_OFFSET  0x20230
#define RK3528_PULL_GPIO4_OFFSET  0x10240

static int rk3528_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;

	if (bank->bank_num == 0)
		*reg = RK3528_PULL_GPIO0_OFFSET;
	else if (bank->bank_num == 1)
		*reg = RK3528_PULL_GPIO1_OFFSET;
	else if (bank->bank_num == 2)
		*reg = RK3528_PULL_GPIO2_OFFSET;
	else if (bank->bank_num == 3)
		*reg = RK3528_PULL_GPIO3_OFFSET;
	else if (bank->bank_num == 4)
		*reg = RK3528_PULL_GPIO4_OFFSET;
	else
		dev_err(info->dev, "unsupported bank_num %d\n", bank->bank_num);

	*reg += ((pin_num / RK3528_PULL_PINS_PER_REG) * 4);
	*bit = pin_num % RK3528_PULL_PINS_PER_REG;
	*bit *= RK3528_PULL_BITS_PER_PIN;

	return 0;
}
#define RK3528_SMT_BITS_PER_PIN  1
#define RK3528_SMT_PINS_PER_REG  8
#define RK3528_SMT_GPIO0_OFFSET  0x400
#define RK3528_SMT_GPIO1_OFFSET  0x20410
#define RK3528_SMT_GPIO2_OFFSET  0x30420
#define RK3528_SMT_GPIO3_OFFSET  0x20430
#define RK3528_SMT_GPIO4_OFFSET  0x10440

static int rk3528_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;

	if (bank->bank_num == 0)
		*reg = RK3528_SMT_GPIO0_OFFSET;
	else if (bank->bank_num == 1)
		*reg = RK3528_SMT_GPIO1_OFFSET;
	else if (bank->bank_num == 2)
		*reg = RK3528_SMT_GPIO2_OFFSET;
	else if (bank->bank_num == 3)
		*reg = RK3528_SMT_GPIO3_OFFSET;
	else if (bank->bank_num == 4)
		*reg = RK3528_SMT_GPIO4_OFFSET;
	else
		dev_err(info->dev, "unsupported bank_num %d\n", bank->bank_num);

	*reg += ((pin_num / RK3528_SMT_PINS_PER_REG) * 4);
	*bit = pin_num % RK3528_SMT_PINS_PER_REG;
	*bit *= RK3528_SMT_BITS_PER_PIN;

	return 0;
}

#define RK3562_DRV_BITS_PER_PIN  8
#define RK3562_DRV_PINS_PER_REG  2
#define RK3562_DRV_GPIO0_OFFSET  0x20070
#define RK3562_DRV_GPIO1_OFFSET  0x200
#define RK3562_DRV_GPIO2_OFFSET  0x240
#define RK3562_DRV_GPIO3_OFFSET  0x10280
#define RK3562_DRV_GPIO4_OFFSET  0x102C0

static int rk3562_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	switch (bank->bank_num) {
	case 0:
		*reg = RK3562_DRV_GPIO0_OFFSET;
		break;

	case 1:
		*reg = RK3562_DRV_GPIO1_OFFSET;
		break;

	case 2:
		*reg = RK3562_DRV_GPIO2_OFFSET;
		break;

	case 3:
		*reg = RK3562_DRV_GPIO3_OFFSET;
		break;

	case 4:
		*reg = RK3562_DRV_GPIO4_OFFSET;
		break;

	default:
		dev_err(info->dev, "unsupported bank_num %d\n", bank->bank_num);
		break;
	}

	*reg += ((pin_num / RK3562_DRV_PINS_PER_REG) * 4);
	*bit = pin_num % RK3562_DRV_PINS_PER_REG;
	*bit *= RK3562_DRV_BITS_PER_PIN;

	return 0;
}

#define RK3562_PULL_BITS_PER_PIN  2
#define RK3562_PULL_PINS_PER_REG  8
#define RK3562_PULL_GPIO0_OFFSET  0x20020
#define RK3562_PULL_GPIO1_OFFSET  0x80
#define RK3562_PULL_GPIO2_OFFSET  0x90
#define RK3562_PULL_GPIO3_OFFSET  0x100A0
#define RK3562_PULL_GPIO4_OFFSET  0x100B0

static int rk3562_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	switch (bank->bank_num) {
	case 0:
		*reg = RK3562_PULL_GPIO0_OFFSET;
		break;

	case 1:
		*reg = RK3562_PULL_GPIO1_OFFSET;
		break;

	case 2:
		*reg = RK3562_PULL_GPIO2_OFFSET;
		break;

	case 3:
		*reg = RK3562_PULL_GPIO3_OFFSET;
		break;

	case 4:
		*reg = RK3562_PULL_GPIO4_OFFSET;
		break;

	default:
		dev_err(info->dev, "unsupported bank_num %d\n", bank->bank_num);
		break;
	}

	*reg += ((pin_num / RK3562_PULL_PINS_PER_REG) * 4);
	*bit = pin_num % RK3562_PULL_PINS_PER_REG;
	*bit *= RK3562_PULL_BITS_PER_PIN;

	return 0;
}

#define RK3562_SMT_BITS_PER_PIN  2
#define RK3562_SMT_PINS_PER_REG  8
#define RK3562_SMT_GPIO0_OFFSET  0x20030
#define RK3562_SMT_GPIO1_OFFSET  0xC0
#define RK3562_SMT_GPIO2_OFFSET  0xD0
#define RK3562_SMT_GPIO3_OFFSET  0x100E0
#define RK3562_SMT_GPIO4_OFFSET  0x100F0

static int rk3562_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	switch (bank->bank_num) {
	case 0:
		*reg = RK3562_SMT_GPIO0_OFFSET;
		break;

	case 1:
		*reg = RK3562_SMT_GPIO1_OFFSET;
		break;

	case 2:
		*reg = RK3562_SMT_GPIO2_OFFSET;
		break;

	case 3:
		*reg = RK3562_SMT_GPIO3_OFFSET;
		break;

	case 4:
		*reg = RK3562_SMT_GPIO4_OFFSET;
		break;

	default:
		dev_err(info->dev, "unsupported bank_num %d\n", bank->bank_num);
		break;
	}

	*reg += ((pin_num / RK3562_SMT_PINS_PER_REG) * 4);
	*bit = pin_num % RK3562_SMT_PINS_PER_REG;
	*bit *= RK3562_SMT_BITS_PER_PIN;

	return 0;
}

#define RK3568_PULL_PMU_OFFSET  0x20
#define RK3568_PULL_GRF_OFFSET  0x80
#define RK3568_PULL_BITS_PER_PIN 2
#define RK3568_PULL_PINS_PER_REG 8
#define RK3568_PULL_BANK_STRIDE  0x10

static int rk3568_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RK3568_PULL_PMU_OFFSET;
		*reg += bank->bank_num * RK3568_PULL_BANK_STRIDE;
		*reg += ((pin_num / RK3568_PULL_PINS_PER_REG) * 4);

		*bit = pin_num % RK3568_PULL_PINS_PER_REG;
		*bit *= RK3568_PULL_BITS_PER_PIN;
	} else {
		*regmap = info->regmap_base;
		*reg = RK3568_PULL_GRF_OFFSET;
		*reg += (bank->bank_num - 1) * RK3568_PULL_BANK_STRIDE;
		*reg += ((pin_num / RK3568_PULL_PINS_PER_REG) * 4);

		*bit = (pin_num % RK3568_PULL_PINS_PER_REG);
		*bit *= RK3568_PULL_BITS_PER_PIN;
	}

	return 0;
}

#define RK3568_DRV_PMU_OFFSET  0x70
#define RK3568_DRV_GRF_OFFSET  0x200
#define RK3568_DRV_BITS_PER_PIN  8
#define RK3568_DRV_PINS_PER_REG  2
#define RK3568_DRV_BANK_STRIDE  0x40

static int rk3568_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 32 pins of the first bank are located in PMU */
	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RK3568_DRV_PMU_OFFSET;
		*reg += ((pin_num / RK3568_DRV_PINS_PER_REG) * 4);

		*bit = pin_num % RK3568_DRV_PINS_PER_REG;
		*bit *= RK3568_DRV_BITS_PER_PIN;
	} else {
		*regmap = info->regmap_base;
		*reg = RK3568_DRV_GRF_OFFSET;
		*reg += (bank->bank_num - 1) * RK3568_DRV_BANK_STRIDE;
		*reg += ((pin_num / RK3568_DRV_PINS_PER_REG) * 4);

		*bit = (pin_num % RK3568_DRV_PINS_PER_REG);
		*bit *= RK3568_DRV_BITS_PER_PIN;
	}

	return 0;
}

#define RK3576_DRV_BITS_PER_PIN  4
#define RK3576_DRV_PINS_PER_REG  4
#define RK3576_DRV_GPIO0_AL_OFFSET 0x10
#define RK3576_DRV_GPIO0_BH_OFFSET 0x2014
#define RK3576_DRV_GPIO1_OFFSET  0x6020
#define RK3576_DRV_GPIO2_OFFSET  0x6040
#define RK3576_DRV_GPIO3_OFFSET  0x6060
#define RK3576_DRV_GPIO4_AL_OFFSET 0x6080
#define RK3576_DRV_GPIO4_CL_OFFSET 0xA090
#define RK3576_DRV_GPIO4_DL_OFFSET 0xB098

static int rk3576_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;

	if (bank->bank_num == 0 && pin_num < 12)
		*reg = RK3576_DRV_GPIO0_AL_OFFSET;
	else if (bank->bank_num == 0)
		*reg = RK3576_DRV_GPIO0_BH_OFFSET - 0xc;
	else if (bank->bank_num == 1)
		*reg = RK3576_DRV_GPIO1_OFFSET;
	else if (bank->bank_num == 2)
		*reg = RK3576_DRV_GPIO2_OFFSET;
	else if (bank->bank_num == 3)
		*reg = RK3576_DRV_GPIO3_OFFSET;
	else if (bank->bank_num == 4 && pin_num < 16)
		*reg = RK3576_DRV_GPIO4_AL_OFFSET;
	else if (bank->bank_num == 4 && pin_num < 24)
		*reg = RK3576_DRV_GPIO4_CL_OFFSET - 0x10;
	else if (bank->bank_num == 4)
		*reg = RK3576_DRV_GPIO4_DL_OFFSET - 0x18;
	else
		dev_err(info->dev, "unsupported bank_num %d\n", bank->bank_num);

	*reg += ((pin_num / RK3576_DRV_PINS_PER_REG) * 4);
	*bit = pin_num % RK3576_DRV_PINS_PER_REG;
	*bit *= RK3576_DRV_BITS_PER_PIN;

	return 0;
}

#define RK3576_PULL_BITS_PER_PIN 2
#define RK3576_PULL_PINS_PER_REG 8
#define RK3576_PULL_GPIO0_AL_OFFSET 0x20
#define RK3576_PULL_GPIO0_BH_OFFSET 0x2028
#define RK3576_PULL_GPIO1_OFFSET 0x6110
#define RK3576_PULL_GPIO2_OFFSET 0x6120
#define RK3576_PULL_GPIO3_OFFSET 0x6130
#define RK3576_PULL_GPIO4_AL_OFFSET 0x6140
#define RK3576_PULL_GPIO4_CL_OFFSET 0xA148
#define RK3576_PULL_GPIO4_DL_OFFSET 0xB14C

static int rk3576_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;

	if (bank->bank_num == 0 && pin_num < 12)
		*reg = RK3576_PULL_GPIO0_AL_OFFSET;
	else if (bank->bank_num == 0)
		*reg = RK3576_PULL_GPIO0_BH_OFFSET - 0x4;
	else if (bank->bank_num == 1)
		*reg = RK3576_PULL_GPIO1_OFFSET;
	else if (bank->bank_num == 2)
		*reg = RK3576_PULL_GPIO2_OFFSET;
	else if (bank->bank_num == 3)
		*reg = RK3576_PULL_GPIO3_OFFSET;
	else if (bank->bank_num == 4 && pin_num < 16)
		*reg = RK3576_PULL_GPIO4_AL_OFFSET;
	else if (bank->bank_num == 4 && pin_num < 24)
		*reg = RK3576_PULL_GPIO4_CL_OFFSET - 0x8;
	else if (bank->bank_num == 4)
		*reg = RK3576_PULL_GPIO4_DL_OFFSET - 0xc;
	else
		dev_err(info->dev, "unsupported bank_num %d\n", bank->bank_num);

	*reg += ((pin_num / RK3576_PULL_PINS_PER_REG) * 4);
	*bit = pin_num % RK3576_PULL_PINS_PER_REG;
	*bit *= RK3576_PULL_BITS_PER_PIN;

	return 0;
}

#endif

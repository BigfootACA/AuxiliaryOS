/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RV1103B_RK3288_REGISTERS_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RV1103B_RK3288_REGISTERS_H

#include"mux-routes-and-px30-rv1103b-registers.h"

#define RV1103B_SMT_BITS_PER_PIN  1
#define RV1103B_SMT_PINS_PER_REG  8
#define RV1103B_SMT_GPIO0_A_OFFSET  0x40400
#define RV1103B_SMT_GPIO0_B_OFFSET  0x50404
#define RV1103B_SMT_GPIO1_A01_OFFSET  0x410
#define RV1103B_SMT_GPIO1_A67_OFFSET  0x10410
#define RV1103B_SMT_GPIO2_OFFSET  0x30420
#define RV1103B_SMT_GPIO2_SARADC_OFFSET  0x3080C

static int rv1103b_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	int ret = 0;

	*regmap = info->regmap_base;
	switch (bank->bank_num) {
	case 0:
		if (pin_num < 7)
			*reg = RV1103B_SMT_GPIO0_A_OFFSET;
		else if (pin_num > 7 && pin_num < 14)
			*reg = RV1103B_SMT_GPIO0_B_OFFSET - 0x4;
		else
			ret = EINVAL;
		break;

	case 1:
		if (pin_num < 6)
			*reg = RV1103B_SMT_GPIO1_A01_OFFSET;
		else if (pin_num >= 6 && pin_num < 23)
			*reg = RV1103B_SMT_GPIO1_A67_OFFSET;
		else if (pin_num >= 24 && pin_num < 30)
			*reg = RV1103B_SMT_GPIO1_A67_OFFSET;
		else
			ret = EINVAL;
		break;

	case 2:
		if (pin_num < 12) {
			*reg = RV1103B_SMT_GPIO2_OFFSET;
		} else if (pin_num >= 16) {
			ret = EINVAL;
		} else {
			*reg = RV1103B_SMT_GPIO2_SARADC_OFFSET;
			*bit = 8;

			return 0;
		}
		break;

	default:
		ret = EINVAL;
		break;
	}

	if (ret) {
		dev_err(info->dev, "unsupported bank_num %d pin_num %d\n", bank->bank_num, pin_num);

		return ret;
	}

	*reg += ((pin_num / RV1103B_SMT_PINS_PER_REG) * 4);
	*bit = pin_num % RV1103B_SMT_PINS_PER_REG;
	*bit *= RV1103B_SMT_BITS_PER_PIN;

	return 0;
}
#define RV1108_PULL_PMU_OFFSET  0x10
#define RV1108_PULL_OFFSET  0x110
#define RV1108_PULL_PINS_PER_REG 8
#define RV1108_PULL_BITS_PER_PIN 2
#define RV1108_PULL_BANK_STRIDE  16

static int rv1108_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 24 pins of the first bank are located in PMU */
	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RV1108_PULL_PMU_OFFSET;
	} else {
		*reg = RV1108_PULL_OFFSET;
		*regmap = info->regmap_base;
		/* correct the offset, as we're starting with the 2nd bank */
		*reg -= 0x10;
		*reg += bank->bank_num * RV1108_PULL_BANK_STRIDE;
	}

	*reg += ((pin_num / RV1108_PULL_PINS_PER_REG) * 4);
	*bit = (pin_num % RV1108_PULL_PINS_PER_REG);
	*bit *= RV1108_PULL_BITS_PER_PIN;

	return 0;
}
#define RV1108_DRV_PMU_OFFSET  0x20
#define RV1108_DRV_GRF_OFFSET  0x210
#define RV1108_DRV_BITS_PER_PIN  2
#define RV1108_DRV_PINS_PER_REG  8
#define RV1108_DRV_BANK_STRIDE  16

static int rv1108_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 24 pins of the first bank are located in PMU */
	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RV1108_DRV_PMU_OFFSET;
	} else {
		*regmap = info->regmap_base;
		*reg = RV1108_DRV_GRF_OFFSET;

		/* correct the offset, as we're starting with the 2nd bank */
		*reg -= 0x10;
		*reg += bank->bank_num * RV1108_DRV_BANK_STRIDE;
	}

	*reg += ((pin_num / RV1108_DRV_PINS_PER_REG) * 4);
	*bit = pin_num % RV1108_DRV_PINS_PER_REG;
	*bit *= RV1108_DRV_BITS_PER_PIN;

	return 0;
}

#define RV1108_SCHMITT_PMU_OFFSET  0x30
#define RV1108_SCHMITT_GRF_OFFSET  0x388
#define RV1108_SCHMITT_BANK_STRIDE  8
#define RV1108_SCHMITT_PINS_PER_GRF_REG  16
#define RV1108_SCHMITT_PINS_PER_PMU_REG  8

static int rv1108_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	int pins_per_reg;

	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RV1108_SCHMITT_PMU_OFFSET;
		pins_per_reg = RV1108_SCHMITT_PINS_PER_PMU_REG;
	} else {
		*regmap = info->regmap_base;
		*reg = RV1108_SCHMITT_GRF_OFFSET;
		pins_per_reg = RV1108_SCHMITT_PINS_PER_GRF_REG;
		*reg += (bank->bank_num  - 1) * RV1108_SCHMITT_BANK_STRIDE;
	}
	*reg += ((pin_num / pins_per_reg) * 4);
	*bit = pin_num % pins_per_reg;

	return 0;
}

#define RV1126_PULL_PMU_OFFSET  0x40
#define RV1126_PULL_GRF_GPIO1A0_OFFSET 0x10108
#define RV1126_PULL_PINS_PER_REG 8
#define RV1126_PULL_BITS_PER_PIN 2
#define RV1126_PULL_BANK_STRIDE  16
#define RV1126_GPIO_C4_D7(p)  (p >= 20 && p <= 31) /* GPIO0_C4 ~ GPIO0_D7 */

static int rv1126_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 24 pins of the first bank are located in PMU */
	if (bank->bank_num == 0) {
		if (RV1126_GPIO_C4_D7(pin_num)) {
			*regmap = info->regmap_base;
			*reg = RV1126_PULL_GRF_GPIO1A0_OFFSET;
			*reg -= (((31 - pin_num) / RV1126_PULL_PINS_PER_REG + 1) * 4);
			*bit = pin_num % RV1126_PULL_PINS_PER_REG;
			*bit *= RV1126_PULL_BITS_PER_PIN;
			return 0;
		}
		*regmap = info->regmap_pmu;
		*reg = RV1126_PULL_PMU_OFFSET;
	} else {
		*reg = RV1126_PULL_GRF_GPIO1A0_OFFSET;
		*regmap = info->regmap_base;
		*reg += (bank->bank_num - 1) * RV1126_PULL_BANK_STRIDE;
	}

	*reg += ((pin_num / RV1126_PULL_PINS_PER_REG) * 4);
	*bit = (pin_num % RV1126_PULL_PINS_PER_REG);
	*bit *= RV1126_PULL_BITS_PER_PIN;

	return 0;
}

#define RV1126_DRV_PMU_OFFSET  0x20
#define RV1126_DRV_GRF_GPIO1A0_OFFSET 0x10090
#define RV1126_DRV_BITS_PER_PIN  4
#define RV1126_DRV_PINS_PER_REG  4
#define RV1126_DRV_BANK_STRIDE  32

static int rv1126_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 24 pins of the first bank are located in PMU */
	if (bank->bank_num == 0) {
		if (RV1126_GPIO_C4_D7(pin_num)) {
			*regmap = info->regmap_base;
			*reg = RV1126_DRV_GRF_GPIO1A0_OFFSET;
			*reg -= (((31 - pin_num) / RV1126_DRV_PINS_PER_REG + 1) * 4);
			*reg -= 0x4;
			*bit = pin_num % RV1126_DRV_PINS_PER_REG;
			*bit *= RV1126_DRV_BITS_PER_PIN;
			return 0;
		}
		*regmap = info->regmap_pmu;
		*reg = RV1126_DRV_PMU_OFFSET;
	} else {
		*regmap = info->regmap_base;
		*reg = RV1126_DRV_GRF_GPIO1A0_OFFSET;
		*reg += (bank->bank_num - 1) * RV1126_DRV_BANK_STRIDE;
	}

	*reg += ((pin_num / RV1126_DRV_PINS_PER_REG) * 4);
	*bit = pin_num % RV1126_DRV_PINS_PER_REG;
	*bit *= RV1126_DRV_BITS_PER_PIN;

	return 0;
}

#define RV1126_SCHMITT_PMU_OFFSET  0x60
#define RV1126_SCHMITT_GRF_GPIO1A0_OFFSET 0x10188
#define RV1126_SCHMITT_BANK_STRIDE  16
#define RV1126_SCHMITT_PINS_PER_GRF_REG  8
#define RV1126_SCHMITT_PINS_PER_PMU_REG  8

static int rv1126_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	int pins_per_reg;

	if (bank->bank_num == 0) {
		if (RV1126_GPIO_C4_D7(pin_num)) {
			*regmap = info->regmap_base;
			*reg = RV1126_SCHMITT_GRF_GPIO1A0_OFFSET;
			*reg -= (((31 - pin_num) / RV1126_SCHMITT_PINS_PER_GRF_REG + 1) * 4);
			*bit = pin_num % RV1126_SCHMITT_PINS_PER_GRF_REG;
			return 0;
		}
		*regmap = info->regmap_pmu;
		*reg = RV1126_SCHMITT_PMU_OFFSET;
		pins_per_reg = RV1126_SCHMITT_PINS_PER_PMU_REG;
	} else {
		*regmap = info->regmap_base;
		*reg = RV1126_SCHMITT_GRF_GPIO1A0_OFFSET;
		pins_per_reg = RV1126_SCHMITT_PINS_PER_GRF_REG;
		*reg += (bank->bank_num - 1) * RV1126_SCHMITT_BANK_STRIDE;
	}
	*reg += ((pin_num / pins_per_reg) * 4);
	*bit = pin_num % pins_per_reg;

	return 0;
}

#define RK3308_SCHMITT_PINS_PER_REG  8
#define RK3308_SCHMITT_BANK_STRIDE  16
#define RK3308_SCHMITT_GRF_OFFSET  0x1a0

static int rk3308_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	*reg = RK3308_SCHMITT_GRF_OFFSET;

	*reg += bank->bank_num * RK3308_SCHMITT_BANK_STRIDE;
	*reg += ((pin_num / RK3308_SCHMITT_PINS_PER_REG) * 4);
	*bit = pin_num % RK3308_SCHMITT_PINS_PER_REG;

	return 0;
}

#define RK2928_PULL_OFFSET  0x118
#define RK2928_PULL_PINS_PER_REG 16
#define RK2928_PULL_BANK_STRIDE  8

static int rk2928_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	*reg = RK2928_PULL_OFFSET;
	*reg += bank->bank_num * RK2928_PULL_BANK_STRIDE;
	*reg += (pin_num / RK2928_PULL_PINS_PER_REG) * 4;

	*bit = pin_num % RK2928_PULL_PINS_PER_REG;

	return 0;
};

#define RK3128_PULL_OFFSET 0x118

static int rk3128_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	*reg = RK3128_PULL_OFFSET;
	*reg += bank->bank_num * RK2928_PULL_BANK_STRIDE;
	*reg += ((pin_num / RK2928_PULL_PINS_PER_REG) * 4);

	*bit = pin_num % RK2928_PULL_PINS_PER_REG;

	return 0;
}

#define RK3188_PULL_OFFSET  0x164
#define RK3188_PULL_BITS_PER_PIN 2
#define RK3188_PULL_PINS_PER_REG 8
#define RK3188_PULL_BANK_STRIDE  16
#define RK3188_PULL_PMU_OFFSET  0x64

static int rk3188_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 12 pins of the first bank are located elsewhere */
	if (bank->bank_num == 0 && pin_num < 12) {
		*regmap = info->regmap_pmu ? info->regmap_pmu : bank->regmap_pull;
		*reg = info->regmap_pmu ? RK3188_PULL_PMU_OFFSET : 0;
		*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);
		*bit = pin_num % RK3188_PULL_PINS_PER_REG;
		*bit *= RK3188_PULL_BITS_PER_PIN;
	} else {
		*regmap = info->regmap_pull ? info->regmap_pull : info->regmap_base;
		*reg = info->regmap_pull ? 0 : RK3188_PULL_OFFSET;

		/* correct the offset, as it is the 2nd pull register */
		*reg -= 4;
		*reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
		*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

		/*
		 * The bits in these registers have an inverse ordering
		 * with the lowest pin being in bits 15:14 and the highest
		 * pin in bits 1:0
		 */
		*bit = 7 - (pin_num % RK3188_PULL_PINS_PER_REG);
		*bit *= RK3188_PULL_BITS_PER_PIN;
	}

	return 0;
}
#define RK3288_PULL_OFFSET  0x140
static int rk3288_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 24 pins of the first bank are located in PMU */
	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RK3188_PULL_PMU_OFFSET;

		*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);
		*bit = pin_num % RK3188_PULL_PINS_PER_REG;
		*bit *= RK3188_PULL_BITS_PER_PIN;
	} else {
		*regmap = info->regmap_base;
		*reg = RK3288_PULL_OFFSET;

		/* correct the offset, as we're starting with the 2nd bank */
		*reg -= 0x10;
		*reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
		*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

		*bit = (pin_num % RK3188_PULL_PINS_PER_REG);
		*bit *= RK3188_PULL_BITS_PER_PIN;
	}

	return 0;
}

#define RK3288_DRV_PMU_OFFSET  0x70
#define RK3288_DRV_GRF_OFFSET  0x1c0
#define RK3288_DRV_BITS_PER_PIN  2
#define RK3288_DRV_PINS_PER_REG  8
#define RK3288_DRV_BANK_STRIDE  16

static int rk3288_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 24 pins of the first bank are located in PMU */
	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RK3288_DRV_PMU_OFFSET;

		*reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);
		*bit = pin_num % RK3288_DRV_PINS_PER_REG;
		*bit *= RK3288_DRV_BITS_PER_PIN;
	} else {
		*regmap = info->regmap_base;
		*reg = RK3288_DRV_GRF_OFFSET;

		/* correct the offset, as we're starting with the 2nd bank */
		*reg -= 0x10;
		*reg += bank->bank_num * RK3288_DRV_BANK_STRIDE;
		*reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);

		*bit = (pin_num % RK3288_DRV_PINS_PER_REG);
		*bit *= RK3288_DRV_BITS_PER_PIN;
	}

	return 0;
}

#endif

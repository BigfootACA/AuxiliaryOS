/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3228_RK3506_REGISTERS_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_ROCKCHIP_RK3228_RK3506_REGISTERS_H

#include"rv1103b-rk3288-registers.h"

#define RK3228_PULL_OFFSET  0x100

static int rk3228_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	*reg = RK3228_PULL_OFFSET;
	*reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
	*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

	*bit = (pin_num % RK3188_PULL_PINS_PER_REG);
	*bit *= RK3188_PULL_BITS_PER_PIN;

	return 0;
}
#define RK3228_DRV_GRF_OFFSET  0x200

static int rk3228_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	*reg = RK3228_DRV_GRF_OFFSET;
	*reg += bank->bank_num * RK3288_DRV_BANK_STRIDE;
	*reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);

	*bit = (pin_num % RK3288_DRV_PINS_PER_REG);
	*bit *= RK3288_DRV_BITS_PER_PIN;

	return 0;
}
#define RK3308_PULL_OFFSET  0xa0

static int rk3308_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	*reg = RK3308_PULL_OFFSET;
	*reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
	*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

	*bit = (pin_num % RK3188_PULL_PINS_PER_REG);
	*bit *= RK3188_PULL_BITS_PER_PIN;

	return 0;
}

#define RK3308_DRV_GRF_OFFSET  0x100

static int rk3308_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	*regmap = info->regmap_base;
	*reg = RK3308_DRV_GRF_OFFSET;
	*reg += bank->bank_num * RK3288_DRV_BANK_STRIDE;
	*reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);

	*bit = (pin_num % RK3288_DRV_PINS_PER_REG);
	*bit *= RK3288_DRV_BITS_PER_PIN;

	return 0;
}

#define RK3368_PULL_GRF_OFFSET  0x100
#define RK3368_PULL_PMU_OFFSET  0x10

static int rk3368_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 32 pins of the first bank are located in PMU */
	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RK3368_PULL_PMU_OFFSET;

		*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);
		*bit = pin_num % RK3188_PULL_PINS_PER_REG;
		*bit *= RK3188_PULL_BITS_PER_PIN;
	} else {
		*regmap = info->regmap_base;
		*reg = RK3368_PULL_GRF_OFFSET;

		/* correct the offset, as we're starting with the 2nd bank */
		*reg -= 0x10;
		*reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
		*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

		*bit = (pin_num % RK3188_PULL_PINS_PER_REG);
		*bit *= RK3188_PULL_BITS_PER_PIN;
	}

	return 0;
}

#define RK3368_DRV_PMU_OFFSET  0x20
#define RK3368_DRV_GRF_OFFSET  0x200

static int rk3368_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The first 32 pins of the first bank are located in PMU */
	if (bank->bank_num == 0) {
		*regmap = info->regmap_pmu;
		*reg = RK3368_DRV_PMU_OFFSET;

		*reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);
		*bit = pin_num % RK3288_DRV_PINS_PER_REG;
		*bit *= RK3288_DRV_BITS_PER_PIN;
	} else {
		*regmap = info->regmap_base;
		*reg = RK3368_DRV_GRF_OFFSET;

		/* correct the offset, as we're starting with the 2nd bank */
		*reg -= 0x10;
		*reg += bank->bank_num * RK3288_DRV_BANK_STRIDE;
		*reg += ((pin_num / RK3288_DRV_PINS_PER_REG) * 4);

		*bit = (pin_num % RK3288_DRV_PINS_PER_REG);
		*bit *= RK3288_DRV_BITS_PER_PIN;
	}

	return 0;
}

#define RK3399_PULL_GRF_OFFSET  0xe040
#define RK3399_PULL_PMU_OFFSET  0x40
#define RK3399_DRV_3BITS_PER_PIN 3

static int rk3399_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;

	/* The bank0:16 and bank1:32 pins are located in PMU */
	if ((bank->bank_num == 0) || (bank->bank_num == 1)) {
		*regmap = info->regmap_pmu;
		*reg = RK3399_PULL_PMU_OFFSET;

		*reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;

		*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);
		*bit = pin_num % RK3188_PULL_PINS_PER_REG;
		*bit *= RK3188_PULL_BITS_PER_PIN;
	} else {
		*regmap = info->regmap_base;
		*reg = RK3399_PULL_GRF_OFFSET;

		/* correct the offset, as we're starting with the 3rd bank */
		*reg -= 0x20;
		*reg += bank->bank_num * RK3188_PULL_BANK_STRIDE;
		*reg += ((pin_num / RK3188_PULL_PINS_PER_REG) * 4);

		*bit = (pin_num % RK3188_PULL_PINS_PER_REG);
		*bit *= RK3188_PULL_BITS_PER_PIN;
	}

	return 0;
}

static int rk3399_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	int drv_num = (pin_num / 8);

	/*  The bank0:16 and bank1:32 pins are located in PMU */
	if ((bank->bank_num == 0) || (bank->bank_num == 1))
		*regmap = info->regmap_pmu;
	else
		*regmap = info->regmap_base;

	*reg = bank->drv[drv_num].offset;
	if ((bank->drv[drv_num].drv_type == DRV_TYPE_IO_1V8_3V0_AUTO) ||
	(bank->drv[drv_num].drv_type == DRV_TYPE_IO_3V3_ONLY))
		*bit = (pin_num % 8) * 3;
	else
		*bit = (pin_num % 8) * 2;

	return 0;
}

#define RK3506_DRV_BITS_PER_PIN  8
#define RK3506_DRV_PINS_PER_REG  2
#define RK3506_DRV_GPIO0_A_OFFSET 0x100
#define RK3506_DRV_GPIO0_D_OFFSET 0x830
#define RK3506_DRV_GPIO1_OFFSET  0x140
#define RK3506_DRV_GPIO2_OFFSET  0x180
#define RK3506_DRV_GPIO3_OFFSET  0x1c0
#define RK3506_DRV_GPIO4_OFFSET  0x840

static int rk3506_calc_drv_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	int ret = 0;

	switch (bank->bank_num) {
	case 0:
		*regmap = info->regmap_pmu;
		if (pin_num > 24) {
			ret = EINVAL;
		} else if (pin_num < 24) {
			*reg = RK3506_DRV_GPIO0_A_OFFSET;
		} else {
			*reg = RK3506_DRV_GPIO0_D_OFFSET;
			*bit = 3;

			return 0;
		}
		break;

	case 1:
		*regmap = info->regmap_ioc1;
		if (pin_num < 28)
			*reg = RK3506_DRV_GPIO1_OFFSET;
		else
			ret = EINVAL;
		break;

	case 2:
		*regmap = info->regmap_base;
		if (pin_num < 17)
			*reg = RK3506_DRV_GPIO2_OFFSET;
		else
			ret = EINVAL;
		break;

	case 3:
		*regmap = info->regmap_base;
		if (pin_num < 15)
			*reg = RK3506_DRV_GPIO3_OFFSET;
		else
			ret = EINVAL;
		break;

	case 4:
		*regmap = info->regmap_base;
		if (pin_num < 8 || pin_num > 11) {
			ret = EINVAL;
		} else {
			*reg = RK3506_DRV_GPIO4_OFFSET;
			*bit = 10;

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

	*reg += ((pin_num / RK3506_DRV_PINS_PER_REG) * 4);
	*bit = pin_num % RK3506_DRV_PINS_PER_REG;
	*bit *= RK3506_DRV_BITS_PER_PIN;

	return 0;
}

#define RK3506_PULL_BITS_PER_PIN 2
#define RK3506_PULL_PINS_PER_REG 8
#define RK3506_PULL_GPIO0_A_OFFSET 0x200
#define RK3506_PULL_GPIO0_D_OFFSET 0x830
#define RK3506_PULL_GPIO1_OFFSET 0x210
#define RK3506_PULL_GPIO2_OFFSET 0x220
#define RK3506_PULL_GPIO3_OFFSET 0x230
#define RK3506_PULL_GPIO4_OFFSET 0x840

static int rk3506_calc_pull_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	int ret = 0;

	switch (bank->bank_num) {
	case 0:
		*regmap = info->regmap_pmu;
		if (pin_num > 24) {
			ret = EINVAL;
		} else if (pin_num < 24) {
			*reg = RK3506_PULL_GPIO0_A_OFFSET;
		} else {
			*reg = RK3506_PULL_GPIO0_D_OFFSET;
			*bit = 5;

			return 0;
		}
		break;

	case 1:
		*regmap = info->regmap_ioc1;
		if (pin_num < 28)
			*reg = RK3506_PULL_GPIO1_OFFSET;
		else
			ret = EINVAL;
		break;

	case 2:
		*regmap = info->regmap_base;
		if (pin_num < 17)
			*reg = RK3506_PULL_GPIO2_OFFSET;
		else
			ret = EINVAL;
		break;

	case 3:
		*regmap = info->regmap_base;
		if (pin_num < 15)
			*reg = RK3506_PULL_GPIO3_OFFSET;
		else
			ret = EINVAL;
		break;

	case 4:
		*regmap = info->regmap_base;
		if (pin_num < 8 || pin_num > 11) {
			ret = EINVAL;
		} else {
			*reg = RK3506_PULL_GPIO4_OFFSET;
			*bit = 13;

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

	*reg += ((pin_num / RK3506_PULL_PINS_PER_REG) * 4);
	*bit = pin_num % RK3506_PULL_PINS_PER_REG;
	*bit *= RK3506_PULL_BITS_PER_PIN;

	return 0;
}

#define RK3506_SMT_BITS_PER_PIN  1
#define RK3506_SMT_PINS_PER_REG  8
#define RK3506_SMT_GPIO0_A_OFFSET 0x400
#define RK3506_SMT_GPIO0_D_OFFSET 0x830
#define RK3506_SMT_GPIO1_OFFSET  0x410
#define RK3506_SMT_GPIO2_OFFSET  0x420
#define RK3506_SMT_GPIO3_OFFSET  0x430
#define RK3506_SMT_GPIO4_OFFSET  0x840

static int rk3506_calc_schmitt_reg_and_bit(struct rockchip_pin_bank *bank,int pin_num,struct regmap **regmap,int *reg,u8 *bit){
	struct rockchip_pinctrl *info = bank->drvdata;
	int ret = 0;

	switch (bank->bank_num) {
	case 0:
		*regmap = info->regmap_pmu;
		if (pin_num > 24) {
			ret = EINVAL;
		} else if (pin_num < 24) {
			*reg = RK3506_SMT_GPIO0_A_OFFSET;
		} else {
			*reg = RK3506_SMT_GPIO0_D_OFFSET;
			*bit = 9;

			return 0;
		}
		break;

	case 1:
		*regmap = info->regmap_ioc1;
		if (pin_num < 28)
			*reg = RK3506_SMT_GPIO1_OFFSET;
		else
			ret = EINVAL;
		break;

	case 2:
		*regmap = info->regmap_base;
		if (pin_num < 17)
			*reg = RK3506_SMT_GPIO2_OFFSET;
		else
			ret = EINVAL;
		break;

	case 3:
		*regmap = info->regmap_base;
		if (pin_num < 15)
			*reg = RK3506_SMT_GPIO3_OFFSET;
		else
			ret = EINVAL;
		break;

	case 4:
		*regmap = info->regmap_base;
		if (pin_num < 8 || pin_num > 11) {
			ret = EINVAL;
		} else {
			*reg = RK3506_SMT_GPIO4_OFFSET;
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

	*reg += ((pin_num / RK3506_SMT_PINS_PER_REG) * 4);
	*bit = pin_num % RK3506_SMT_PINS_PER_REG;
	*bit *= RK3506_SMT_BITS_PER_PIN;

	return 0;
}

#endif

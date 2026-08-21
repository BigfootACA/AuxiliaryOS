/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_REGULATOR_AXP20X_H
#define KERNEL_DRIVERS_POWER_REGULATOR_AXP20X_H

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/connections/i2c.h>
#include<kernel/interaction/input/input.h>
#include<kernel/power/regulator.h>
#include<kernel/sensors/adc.h>
#include<kernel/task/sync.h>

#define AXP20X_PWR_INPUT_STATUS 0x00U
#define AXP20X_PWR_OUT_CTRL     0x12U
#define AXP20X_DCDC2_V_OUT      0x23U
#define AXP20X_DCDC3_V_OUT      0x27U
#define AXP20X_LDO24_V_OUT      0x28U
#define AXP20X_LDO3_V_OUT       0x29U
#define AXP20X_PEK_KEY          0x36U
#define AXP20X_ACIN_V_ADC_H     0x56U
#define AXP20X_VBUS_V_ADC_H     0x5aU
#define AXP20X_TEMP_ADC_H       0x5eU
#define AXP20X_TS_ADC_H         0x62U
#define AXP20X_GPIO0_V_ADC_H    0x64U
#define AXP20X_GPIO1_V_ADC_H    0x66U
#define AXP20X_BATT_V_H         0x78U
#define AXP20X_BATT_CHRG_I_H    0x7aU
#define AXP20X_BATT_DISCHRG_I_H 0x7cU
#define AXP20X_IPSOUT_V_HIGH_H  0x7eU
#define AXP20X_ADC_ENABLE_1     0x82U
#define AXP20X_ADC_ENABLE_2     0x83U

#define AXP22X_PWR_OUT_CTRL1    0x10U
#define AXP22X_PWR_OUT_CTRL2    0x12U
#define AXP22X_PWR_OUT_CTRL3    0x13U
#define AXP22X_DLDO1_V_OUT      0x15U
#define AXP22X_DLDO2_V_OUT      0x16U
#define AXP22X_DLDO3_V_OUT      0x17U
#define AXP22X_DLDO4_V_OUT      0x18U
#define AXP22X_ELDO1_V_OUT      0x19U
#define AXP22X_ELDO2_V_OUT      0x1aU
#define AXP22X_ELDO3_V_OUT      0x1bU
#define AXP22X_DC5LDO_V_OUT     0x1cU
#define AXP22X_DCDC1_V_OUT      0x21U
#define AXP22X_DCDC2_V_OUT      0x22U
#define AXP22X_DCDC3_V_OUT      0x23U
#define AXP22X_DCDC4_V_OUT      0x24U
#define AXP22X_DCDC5_V_OUT      0x25U
#define AXP22X_ALDO1_V_OUT      0x28U
#define AXP22X_ALDO2_V_OUT      0x29U
#define AXP22X_ALDO3_V_OUT      0x2aU
#define AXP22X_LDO_IO0_V_OUT    0x91U
#define AXP22X_LDO_IO1_V_OUT    0x93U

#define AXP20X_PWR_OUT_DCDC2    BIT(4)
#define AXP20X_PWR_OUT_DCDC3    BIT(1)
#define AXP20X_PWR_OUT_LDO2     BIT(2)
#define AXP20X_PWR_OUT_LDO3     BIT(6)
#define AXP20X_PWR_OUT_LDO4     BIT(3)
#define AXP22X_PWR_OUT_DC5LDO   BIT(0)
#define AXP22X_PWR_OUT_DCDC1    BIT(1)
#define AXP22X_PWR_OUT_DCDC2    BIT(2)
#define AXP22X_PWR_OUT_DCDC3    BIT(3)
#define AXP22X_PWR_OUT_DCDC4    BIT(4)
#define AXP22X_PWR_OUT_DCDC5    BIT(5)
#define AXP22X_PWR_OUT_ALDO1    BIT(6)
#define AXP22X_PWR_OUT_ALDO2    BIT(7)
#define AXP22X_PWR_OUT_ELDO1   BIT(0)
#define AXP22X_PWR_OUT_ELDO2   BIT(1)
#define AXP22X_PWR_OUT_ELDO3   BIT(2)
#define AXP22X_PWR_OUT_DLDO1   BIT(3)
#define AXP22X_PWR_OUT_DLDO2   BIT(4)
#define AXP22X_PWR_OUT_DLDO3   BIT(5)
#define AXP22X_PWR_OUT_DLDO4   BIT(6)
#define AXP22X_PWR_OUT_ALDO3   BIT(7)

typedef enum axp20x_variant{
	AXP20X_VARIANT_209=1,
	AXP20X_VARIANT_221,
}axp20x_variant;

typedef struct axp20x_voltage_range{
	uint8_t first;
	uint8_t last;
	uint32_t min_uV;
	uint32_t step_uV;
}axp20x_voltage_range;

typedef struct axp20x_rail_info{
	const char*name;
	const char*supply;
	uint8_t voltage_reg;
	uint8_t voltage_mask;
	uint8_t enable_reg;
	uint8_t enable_mask;
	uint8_t enable_value;
	uint8_t disable_value;
	uint16_t n_voltages;
	uint32_t min_uV;
	uint32_t step_uV;
	uint32_t fixed_uV;
	const axp20x_voltage_range*ranges;
	unsigned range_count;
}axp20x_rail_info;

typedef struct axp20x_adc_channel{
	uint8_t reg;
	adc_channel_type type;
}axp20x_adc_channel;

typedef struct axp20x_data axp20x_data;

typedef struct axp20x_rail{
	axp20x_data*pmic;
	const axp20x_rail_info*info;
	regulator_desc desc;
	regulator_dev*rdev;
}axp20x_rail;

#define AXP20X_MAX_RAILS 20U
#define AXP20X_MAX_ADC_CHANNELS 10U

struct axp20x_data{
	i2c_client*client;
	device dev;
	of_node node;
	axp20x_variant variant;
	mutex lock;
	axp20x_rail rails[AXP20X_MAX_RAILS];
	unsigned rail_count;
	axp20x_adc_channel adc_channels[AXP20X_MAX_ADC_CHANNELS];
	adc_device adc;
	bool adc_registered;
};

extern int axp20x_read(axp20x_data*data,uint8_t reg,uint8_t*value);
extern int axp20x_write(axp20x_data*data,uint8_t reg,uint8_t value);
extern int axp20x_update_bits(axp20x_data*data,uint8_t reg,uint8_t mask,uint8_t value);
extern const regulator_ops axp20x_regulator_ops;
extern int axp20x_register_rails(axp20x_data*data);
extern int axp20x_unregister_rails(axp20x_data*data);
extern int axp20x_register_adc(axp20x_data*data);
extern int axp20x_unregister_adc(axp20x_data*data);

#endif

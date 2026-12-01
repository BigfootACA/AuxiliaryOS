/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SPMI_GPIO_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SPMI_GPIO_H

#define TAG "qcom-spmi-gpio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/spmi.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/irq.h>

#define PMIC_GPIO_ADDRESS_RANGE                    0x100U
#define PMIC_GPIO_REG_TYPE                         0x04U
#define PMIC_GPIO_REG_SUBTYPE                      0x05U
#define PMIC_GPIO_REG_RT_STS                       0x10U
#define PMIC_GPIO_REG_MODE_CTL                     0x40U
#define PMIC_GPIO_REG_DIG_VIN_CTL                  0x41U
#define PMIC_GPIO_REG_DIG_PULL_CTL                 0x42U
#define PMIC_GPIO_REG_DIG_IN_CTL                   0x43U
#define PMIC_GPIO_REG_LV_MV_DIG_OUT_SOURCE_CTL     0x44U
#define PMIC_GPIO_REG_DIG_OUT_CTL                  0x45U
#define PMIC_GPIO_REG_EN_CTL                       0x46U
#define PMIC_GPIO_REG_LV_MV_ANA_PASS_THRU_SEL      0x4aU

#define PMIC_GPIO_TYPE                             0x10U
#define PMIC_GPIO_SUBTYPE_GPIO_4CH                 0x01U
#define PMIC_GPIO_SUBTYPE_GPIOC_4CH                0x05U
#define PMIC_GPIO_SUBTYPE_GPIO_8CH                 0x09U
#define PMIC_GPIO_SUBTYPE_GPIOC_8CH                0x0dU
#define PMIC_GPIO_SUBTYPE_GPIO_LV                  0x10U
#define PMIC_GPIO_SUBTYPE_GPIO_MV                  0x11U
#define PMIC_GPIO_SUBTYPE_GPIO_LV_VIN2             0x12U
#define PMIC_GPIO_SUBTYPE_GPIO_MV_VIN3             0x13U
#define PMIC_GPIO_SUBTYPE_GPIO_LV_VIN2_CLK         0x14U
#define PMIC_GPIO_SUBTYPE_GPIO_MV_VIN3_CLK         0x15U

#define PMIC_GPIO_MODE_VALUE                       BIT(0)
#define PMIC_GPIO_MODE_FUNCTION_SHIFT              1U
#define PMIC_GPIO_MODE_FUNCTION_MASK               0x07U
#define PMIC_GPIO_MODE_DIR_SHIFT                   4U
#define PMIC_GPIO_MODE_DIR_MASK                    0x07U
#define PMIC_GPIO_LV_MV_MODE_DIR_MASK              0x03U
#define PMIC_GPIO_MODE_DIGITAL_INPUT               0U
#define PMIC_GPIO_MODE_DIGITAL_OUTPUT              1U
#define PMIC_GPIO_MODE_DIGITAL_INPUT_OUTPUT        2U
#define PMIC_GPIO_MODE_ANALOG_PASS_THRU            3U

#define PMIC_GPIO_VIN_MASK                         0x07U
#define PMIC_GPIO_PULL_MASK                        0x07U
#define PMIC_GPIO_PULL_UP_30                       0U
#define PMIC_GPIO_PULL_UP_1P5                      1U
#define PMIC_GPIO_PULL_UP_31P5                     2U
#define PMIC_GPIO_PULL_UP_1P5_30                   3U
#define PMIC_GPIO_PULL_DOWN                        4U
#define PMIC_GPIO_PULL_DISABLE                     5U

#define PMIC_GPIO_LV_MV_OUTPUT_INVERT              BIT(7)
#define PMIC_GPIO_LV_MV_OUTPUT_SOURCE_MASK         0x0fU
#define PMIC_GPIO_LV_MV_DIG_IN_DTEST_EN            BIT(7)
#define PMIC_GPIO_LV_MV_DIG_IN_DTEST_MASK          0x07U
#define PMIC_GPIO_DIG_IN_DTEST_MASK                0x0fU
#define PMIC_GPIO_OUT_STRENGTH_MASK                0x03U
#define PMIC_GPIO_OUT_TYPE_SHIFT                   4U
#define PMIC_GPIO_OUT_TYPE_MASK                    0x03U
#define PMIC_GPIO_OUT_BUF_CMOS                     0U
#define PMIC_GPIO_OUT_BUF_OPEN_DRAIN_NMOS          1U
#define PMIC_GPIO_OUT_BUF_OPEN_DRAIN_PMOS          2U
#define PMIC_GPIO_OUT_STRENGTH_LOW                 1U
#define PMIC_GPIO_OUT_STRENGTH_HIGH                3U
#define PMIC_GPIO_MASTER_EN                        BIT(7)
#define PMIC_GPIO_RT_STS_VALUE                     BIT(0)
#define PMIC_GPIO_ANA_MUX_MASK                     0x03U

#define PMIC_GPIO_PHYSICAL_OFFSET                  1U
#define PMIC_GPIO_MAX_PINS                         36U

enum pmic_gpio_function{
	PMIC_GPIO_FUNC_NORMAL,
	PMIC_GPIO_FUNC_PAIRED,
	PMIC_GPIO_FUNC_FUNC1,
	PMIC_GPIO_FUNC_FUNC2,
	PMIC_GPIO_FUNC_FUNC3,
	PMIC_GPIO_FUNC_FUNC4,
	PMIC_GPIO_FUNC_DTEST1,
	PMIC_GPIO_FUNC_DTEST2,
	PMIC_GPIO_FUNC_DTEST3,
	PMIC_GPIO_FUNC_DTEST4,
};

typedef struct pmic_gpio_pad{
	uint16_t base;
	uint8_t num_sources;
	uint8_t power_source;
	uint8_t pull;
	uint8_t strength;
	uint8_t buffer_type;
	uint8_t function;
	uint8_t atest;
	uint8_t dtest_buffer;
	bool enabled;
	bool out_value;
	bool have_buffer;
	bool output_enabled;
	bool input_enabled;
	bool analog_pass;
	bool lv_mv_type;
}pmic_gpio_pad;

typedef struct pmic_gpio_state{
	device*dev;
	spmi_device spmi;
	uint16_t base;
	uint8_t pid_base;
	unsigned npins;
	uint64_t reserved;
	pmic_gpio_pad*pads;
	pinctrl_pin_desc*pins;
	pinctrl_desc desc;
	pinctrl_dev*pctldev;
	gpio_chip gpio;
	irq_chip irqchip;
	irq_domain*domain;
	irq_domain*parent_domain;
	spinlock lock;
}pmic_gpio_state;

typedef struct pmic_gpio_dt_config{
	unsigned function;
	bool function_present;
	int bias;
	int input;
	int output;
	int level;
	int drive;
	bool pull_strength_present;
	bool power_source_present;
	bool drive_strength_present;
	bool atest_present;
	bool dtest_present;
	bool analog_pass;
	uint32_t pull_strength;
	uint32_t power_source;
	uint32_t drive_strength;
	uint32_t atest;
	uint32_t dtest;
}pmic_gpio_dt_config;

extern const char*const pmic_gpio_groups[PMIC_GPIO_MAX_PINS];
extern const char*const pmic_gpio_functions[PMIC_GPIO_FUNC_DTEST4+1];
extern int pmic_gpio_read(pmic_gpio_state*state,const pmic_gpio_pad*pad,uint16_t offset,uint8_t*value);
extern int pmic_gpio_commit(pmic_gpio_state*state,const pmic_gpio_pad*next);
extern int pmic_gpio_populate(pmic_gpio_state*state,pmic_gpio_pad*pad);
extern int pmic_gpio_function_encode(const pmic_gpio_pad*pad,unsigned selector,uint8_t*encoded);
extern int pmic_gpio_update_function(pmic_gpio_state*state,unsigned pin,unsigned selector);
extern int pmic_gpio_configure(pmic_gpio_state*state,unsigned pin,enum pin_config_param param,uint32_t argument);
extern int pmic_gpio_set_direction(pmic_gpio_state*state,unsigned pin,bool input,bool value);
extern int pmic_gpio_of_xlate(gpio_chip*chip,const uint32_t*args,unsigned count,unsigned*offset,unsigned*flags);
extern int pmic_gpio_get_groups_count(pinctrl_dev*pctldev);
extern const char*pmic_gpio_get_group_name(pinctrl_dev*pctldev,unsigned group);
extern int pmic_gpio_get_group_pins(pinctrl_dev*pctldev,unsigned group,const unsigned**pins,unsigned*num_pins);
extern int pmic_gpio_get_functions_count(pinctrl_dev*pctldev);
extern const char*pmic_gpio_get_function_name(pinctrl_dev*pctldev,unsigned function);
extern int pmic_gpio_get_function_groups(pinctrl_dev*pctldev,unsigned function,const char*const**groups,unsigned*num_groups);
extern int pmic_gpio_set_mux(pinctrl_dev*pctldev,unsigned function,unsigned group);
extern int pmic_gpio_pin_config_set(pinctrl_dev*pctldev,unsigned pin,enum pin_config_param param,uint32_t argument);
extern int pmic_gpio_group_config_set(pinctrl_dev*pctldev,unsigned group,enum pin_config_param param,uint32_t argument);
extern bool pmic_gpio_has_property(of_node*node,const char*name);
extern int pmic_gpio_optional_u32(of_node*node,const char*name,bool*present,uint32_t*value);
extern int pmic_gpio_parse_layout(device*dev,unsigned*npins,uint64_t*reserved);
extern int pmic_gpio_probe(device*dev);

#endif

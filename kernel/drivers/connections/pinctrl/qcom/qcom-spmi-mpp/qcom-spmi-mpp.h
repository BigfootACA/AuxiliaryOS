/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SPMI_MPP_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SPMI_MPP_H

#define TAG "qcom-spmi-mpp"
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

#define PMIC_MPP_ADDRESS_RANGE                     0x100U
#define PMIC_MPP_REG_TYPE                          0x04U
#define PMIC_MPP_REG_SUBTYPE                       0x05U
#define PMIC_MPP_REG_RT_STS                        0x10U
#define PMIC_MPP_REG_MODE_CTL                      0x40U
#define PMIC_MPP_REG_DIG_VIN_CTL                   0x41U
#define PMIC_MPP_REG_DIG_PULL_CTL                  0x42U
#define PMIC_MPP_REG_DIG_IN_CTL                    0x43U
#define PMIC_MPP_REG_EN_CTL                        0x46U
#define PMIC_MPP_REG_AOUT_CTL                      0x48U
#define PMIC_MPP_REG_AIN_CTL                       0x4aU
#define PMIC_MPP_REG_SINK_CTL                      0x4cU

#define PMIC_MPP_TYPE                              0x11U
#define PMIC_MPP_SUBTYPE_4CH_NO_ANA_OUT            0x03U
#define PMIC_MPP_SUBTYPE_ULT_4CH_NO_ANA_OUT        0x04U
#define PMIC_MPP_SUBTYPE_4CH_NO_SINK               0x05U
#define PMIC_MPP_SUBTYPE_ULT_4CH_NO_SINK           0x06U
#define PMIC_MPP_SUBTYPE_4CH_FULL_FUNC             0x07U
#define PMIC_MPP_SUBTYPE_8CH_FULL_FUNC             0x0fU

#define PMIC_MPP_RT_STS_VALUE                      BIT(0)
#define PMIC_MPP_MODE_VALUE                        BIT(0)
#define PMIC_MPP_MODE_FUNCTION_SHIFT               1U
#define PMIC_MPP_MODE_FUNCTION_MASK                0x07U
#define PMIC_MPP_MODE_DIR_SHIFT                    4U
#define PMIC_MPP_MODE_DIR_MASK                     0x07U
#define PMIC_MPP_MODE_DIGITAL_INPUT                0U
#define PMIC_MPP_MODE_DIGITAL_OUTPUT               1U
#define PMIC_MPP_MODE_DIGITAL_BIDIR                2U
#define PMIC_MPP_MODE_ANALOG_BIDIR                 3U
#define PMIC_MPP_MODE_ANALOG_INPUT                 4U
#define PMIC_MPP_MODE_ANALOG_OUTPUT                5U
#define PMIC_MPP_MODE_CURRENT_SINK                 6U

#define PMIC_MPP_SELECTOR_NORMAL                   0U
#define PMIC_MPP_SELECTOR_PAIRED                   1U
#define PMIC_MPP_SELECTOR_DTEST_FIRST              4U

#define PMIC_MPP_VIN_MASK                          0x07U
#define PMIC_MPP_PULL_MASK                         0x07U
#define PMIC_MPP_PULL_UP_0P6KOHM                   0U
#define PMIC_MPP_PULL_UP_10KOHM                    1U
#define PMIC_MPP_PULL_UP_30KOHM                    2U
#define PMIC_MPP_PULL_UP_OPEN                      3U
#define PMIC_MPP_AIN_ROUTE_MASK                    0x07U
#define PMIC_MPP_AMUX_ROUTE_ABUS4                  7U
#define PMIC_MPP_MASTER_EN_SHIFT                   7U
#define PMIC_MPP_PHYSICAL_OFFSET                   1U
#define PMIC_MPP_MAX_PINS                          8U
#define PMIC_MPP_IRQ_PID_BASE                      0xc0U

enum pmic_mpp_function{
	PMIC_MPP_FUNC_DIGITAL,
	PMIC_MPP_FUNC_ANALOG,
	PMIC_MPP_FUNC_SINK,
};

typedef struct pmic_mpp_pad{
	uint16_t base;
	uint8_t num_sources;
	uint8_t power_source;
	uint8_t pullup;
	uint8_t drive_strength;
	uint8_t function;
	uint8_t amux_input;
	uint8_t aout_level;
	uint8_t dtest;
	bool enabled;
	bool out_value;
	bool output_enabled;
	bool input_enabled;
	bool paired;
	bool has_pullup;
}pmic_mpp_pad;

typedef struct pmic_mpp_state{
	device*dev;
	spmi_device spmi;
	uint16_t base;
	unsigned npins;
	pmic_mpp_pad*pads;
	pinctrl_pin_desc*pins;
	pinctrl_desc desc;
	pinctrl_dev*pctldev;
	gpio_chip gpio;
	irq_chip irqchip;
	irq_domain*domain;
	irq_domain*parent_domain;
	spinlock lock;
}pmic_mpp_state;

typedef struct pmic_mpp_dt_config{
	unsigned function;
	int bias;
	int input;
	int level;
	bool power_source_present;
	bool drive_strength_present;
	bool amux_present;
	bool aout_present;
	bool dtest_present;
	bool paired_present;
	bool paired;
	uint32_t power_source;
	uint32_t drive_strength;
	uint32_t amux_route;
	uint32_t analog_level;
	uint32_t dtest;
}pmic_mpp_dt_config;

extern const char*const pmic_mpp_groups[PMIC_MPP_MAX_PINS];
extern const char*const pmic_mpp_functions[PMIC_MPP_FUNC_SINK+1];
extern int pmic_mpp_read(pmic_mpp_state*state,const pmic_mpp_pad*pad,uint16_t offset,uint8_t*value);
extern int pmic_mpp_commit(pmic_mpp_state*state,const pmic_mpp_pad*next);
extern int pmic_mpp_populate(pmic_mpp_state*state,pmic_mpp_pad*pad);
extern int pmic_mpp_configure(pmic_mpp_state*state,unsigned pin,
	enum pin_config_param param,uint32_t argument);
extern int pmic_mpp_set_mux(pmic_mpp_state*state,unsigned pin,unsigned function);
extern int pmic_mpp_set_direction(pmic_mpp_state*state,unsigned pin,bool input,bool value);
extern int pmic_mpp_of_xlate(gpio_chip*chip,const uint32_t*args,unsigned count,
	unsigned*offset,unsigned*flags);
extern int pmic_mpp_get_groups_count(pinctrl_dev*pctldev);
extern const char*pmic_mpp_get_group_name(pinctrl_dev*pctldev,unsigned group);
extern int pmic_mpp_get_group_pins(pinctrl_dev*pctldev,unsigned group,
	const unsigned**pins,unsigned*num_pins);
extern int pmic_mpp_get_functions_count(pinctrl_dev*pctldev);
extern const char*pmic_mpp_get_function_name(pinctrl_dev*pctldev,unsigned function);
extern int pmic_mpp_get_function_groups(pinctrl_dev*pctldev,unsigned function,
	const char*const**groups,unsigned*num_groups);
extern int pmic_mpp_pin_config_set(pinctrl_dev*pctldev,unsigned pin,
	enum pin_config_param param,uint32_t argument);
extern int pmic_mpp_group_config_set(pinctrl_dev*pctldev,unsigned group,
	enum pin_config_param param,uint32_t argument);
extern int pmic_mpp_apply_state(pmic_mpp_state*state,of_node*node);
extern int pmic_mpp_parent_hwirq(unsigned pin,uint32_t*parent);
extern int pmic_mpp_irq_translate(irq_domain*domain,const irq_fwspec*spec,
	uint64_t*hwirq,irq_type*type);
extern int pmic_mpp_probe(device*dev);
extern void pmic_mpp_cleanup(pmic_mpp_state*state);

#endif

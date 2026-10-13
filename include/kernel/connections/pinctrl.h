/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_PINCTRL_H
#define _KERNEL_PINCTRL_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif

struct device;
typedef union of_node of_node;
typedef struct pinctrl_dev pinctrl_dev;
typedef struct pinctrl_desc pinctrl_desc;
typedef struct pinctrl_ops pinctrl_ops;
typedef struct pinctrl_pin_desc pinctrl_pin_desc;
typedef struct pinctrl_state pinctrl_state;

enum pin_config_param{
	PIN_CONFIG_BIAS_DISABLE,
	PIN_CONFIG_BIAS_PULL_UP,
	PIN_CONFIG_BIAS_PULL_DOWN,
	PIN_CONFIG_DRIVE_OPEN_DRAIN,
	PIN_CONFIG_DRIVE_OPEN_SOURCE,
	PIN_CONFIG_DRIVE_STRENGTH,
	PIN_CONFIG_INPUT_ENABLE,
	PIN_CONFIG_OUTPUT_ENABLE,
	PIN_CONFIG_OUTPUT,
	PIN_CONFIG_BIAS_HIGH_IMPEDANCE,
	PIN_CONFIG_DRIVE_PUSH_PULL,
	PIN_CONFIG_INPUT_DISABLE,
	PIN_CONFIG_OUTPUT_DISABLE,
	PIN_CONFIG_POWER_SOURCE,
	PIN_CONFIG_BIAS_BUS_HOLD,
	PIN_CONFIG_SLEW_RATE,
};

struct pinctrl_pin_desc{
	unsigned number;
	const char*name;
};

struct pinctrl_ops{
	int(*get_groups_count)(pinctrl_dev*pctldev);
	const char*(*get_group_name)(pinctrl_dev*pctldev,unsigned selector);
	int(*get_group_pins)(pinctrl_dev*pctldev,unsigned selector,const unsigned**pins,unsigned*num_pins);
	int(*get_functions_count)(pinctrl_dev*pctldev);
	const char*(*get_function_name)(pinctrl_dev*pctldev,unsigned selector);
	int(*get_function_groups)(pinctrl_dev*pctldev,unsigned selector,const char*const**groups,unsigned*num_groups);
	int(*set_mux)(pinctrl_dev*pctldev,unsigned function,unsigned group);
	int(*gpio_request_enable)(pinctrl_dev*pctldev,unsigned pin);
	int(*gpio_set_direction)(pinctrl_dev*pctldev,unsigned pin,bool input);
	int(*pin_config_set)(pinctrl_dev*pctldev,unsigned pin,enum pin_config_param param,uint32_t argument);
	int(*group_config_set)(pinctrl_dev*pctldev,unsigned group,enum pin_config_param param,uint32_t argument);
	/* Optional direct DT-state hook for bindings that do not use the
	 * generic function/group string representation. */
	int(*dt_node_apply)(pinctrl_dev*pctldev,of_node*node);
};

struct pinctrl_desc{
	const char*name;
	const pinctrl_pin_desc*pins;
	unsigned npins;
	const pinctrl_ops*ops;
};

extern pinctrl_dev*pinctrl_register(const pinctrl_desc*desc,struct device*dev,void*driver_data);
extern pinctrl_dev*pinctrl_register_node(
	const pinctrl_desc*desc,struct device*dev,void*driver_data,of_node*node
);
extern int pinctrl_unregister(pinctrl_dev*pctldev);
extern void*pinctrl_get_drvdata(pinctrl_dev*pctldev);
extern struct device*pinctrl_get_device(pinctrl_dev*pctldev);
extern pinctrl_dev*pinctrl_find_by_device(struct device*dev);
extern int pinctrl_select_state(struct device*consumer,const char*name);
extern int pinctrl_select_state_from_node(struct device*consumer,of_node*node,const char*name);
extern int pinctrl_apply_default(struct device*consumer);
extern int pinctrl_apply_node(pinctrl_dev*pctldev,of_node*node);
extern int pinctrl_set_mux(pinctrl_dev*pctldev,const char*function,const char*group);
extern int pinctrl_pin_config_set(pinctrl_dev*pctldev,unsigned pin,enum pin_config_param param,uint32_t argument);
extern int pinctrl_group_config_set(pinctrl_dev*pctldev,const char*group,enum pin_config_param param,uint32_t argument);
extern int pinctrl_gpio_request(pinctrl_dev*pctldev,unsigned pin);
extern int pinctrl_gpio_direction(pinctrl_dev*pctldev,unsigned pin,bool input);

#ifdef __cplusplus
}
#endif
#endif

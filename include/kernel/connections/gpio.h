/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_GPIO_H
#define _KERNEL_GPIO_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif

struct device;
typedef union of_node of_node;
typedef struct gpio_chip gpio_chip;
typedef struct gpio_desc gpio_desc;
typedef struct gpio_ops gpio_ops;

enum gpio_flags{
	GPIO_ACTIVE_HIGH=0,
	GPIO_ACTIVE_LOW=1U<<0,
	GPIO_SINGLE_ENDED=1U<<1,
	GPIO_OPEN_SOURCE=GPIO_SINGLE_ENDED,
	GPIO_OPEN_DRAIN=GPIO_SINGLE_ENDED|(1U<<2),
	GPIO_TRANSITORY=1U<<3,
	GPIO_PULL_UP=1U<<4,
	GPIO_PULL_DOWN=1U<<5,
	GPIO_BIAS_DISABLED=1U<<6,
};

enum gpio_direction{
	GPIO_DIRECTION_INPUT,
	GPIO_DIRECTION_OUTPUT,
};

struct gpio_ops{
	int(*request)(gpio_chip*chip,unsigned offset);
	void(*free)(gpio_chip*chip,unsigned offset);
	int(*get_direction)(gpio_chip*chip,unsigned offset);
	int(*direction_input)(gpio_chip*chip,unsigned offset);
	int(*direction_output)(gpio_chip*chip,unsigned offset,bool value);
	int(*get)(gpio_chip*chip,unsigned offset);
	int(*set)(gpio_chip*chip,unsigned offset,bool value);
	int(*set_config)(gpio_chip*chip,unsigned offset,unsigned flags);
	int(*of_xlate)(
		gpio_chip*chip,const uint32_t*args,unsigned count,unsigned*offset,unsigned*flags
	);
};

struct gpio_chip{
	const char*label;
	struct device*dev;
	void*of_fdt;
	int of_node;
	const gpio_ops*ops;
	void*driver_data;
	unsigned ngpio;
	int base;
	gpio_chip*next;
	void*core_data;
	bool registered;
	bool of_node_valid;
};

extern int gpiochip_add(gpio_chip*chip);
/* Prepared chips accept consumers only after publish and generic STARTED. */
extern int gpiochip_prepare(gpio_chip *chip);
extern int gpiochip_publish(gpio_chip *chip);
/* Close new acquisitions; existing descriptors and opens still pin removal. */
extern int gpiochip_unpublish(gpio_chip *chip);
extern int gpiochip_remove(gpio_chip*chip);
extern void*gpiochip_get_data(gpio_chip*chip);
extern gpio_chip*gpiochip_find_by_device(struct device*dev);
extern gpio_desc*gpio_to_desc(gpio_chip*chip,unsigned offset,unsigned flags);
extern gpio_desc*gpiod_get_index(struct device*consumer,const char*id,unsigned index,unsigned flags);
extern gpio_desc*gpiod_get(struct device*consumer,const char*id,unsigned flags);
extern gpio_desc*gpiod_get_index_optional(struct device*consumer,const char*id,unsigned index,unsigned flags);
extern gpio_desc*gpiod_get_optional(struct device*consumer,const char*id,unsigned flags);
extern gpio_desc*gpiod_get_index_from_node(struct device*consumer,of_node*node,const char*id,unsigned index,unsigned flags);
extern gpio_desc*gpiod_get_from_node(struct device*consumer,of_node*node,const char*id,unsigned flags);
extern gpio_desc*gpiod_get_index_optional_from_node(
	struct device*consumer,of_node*node,const char*id,unsigned index,unsigned flags
);
extern gpio_desc*gpiod_get_optional_from_node(struct device*consumer,of_node*node,const char*id,unsigned flags);
extern void gpiod_put(gpio_desc*desc);
extern int gpiod_request(gpio_desc*desc,const char*label);
extern int gpiod_request_shared(gpio_desc*desc,const char*label);
extern void gpiod_free(gpio_desc*desc);
extern int gpiod_get_direction(gpio_desc*desc);
extern int gpiod_direction_input(gpio_desc*desc);
extern int gpiod_direction_output(gpio_desc*desc,bool value);
extern int gpiod_get_value(gpio_desc*desc);
extern int gpiod_set_value(gpio_desc*desc,bool value);
extern int gpiod_set_config(gpio_desc*desc,unsigned flags);
extern unsigned gpiod_get_offset(gpio_desc*desc);
extern unsigned gpiod_get_flags(gpio_desc*desc);
extern gpio_chip*gpiod_get_chip(gpio_desc*desc);
extern int gpiod_to_irq(gpio_desc*desc,unsigned*irq);
extern int gpiochip_apply_hogs(gpio_chip*chip);

#ifdef __cplusplus
}
#endif
#endif

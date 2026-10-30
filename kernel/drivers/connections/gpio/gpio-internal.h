/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_DRIVERS_CONNECTIONS_GPIO_INTERNAL_H
#define KERNEL_DRIVERS_CONNECTIONS_GPIO_INTERNAL_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/connections/gpio.h>
#include"lease.h"

#define GPIO_LINE_LABEL_SIZE 32

struct gpio_desc{
	gpio_chip*chip;
	struct device*consumer;
	unsigned offset;
	unsigned flags;
	bool owns_request;
};

struct gpio_line_state{
	char label[GPIO_LINE_LABEL_SIZE];
	unsigned users;
	unsigned bus_users;
	unsigned request_count;
	unsigned flags;
	uint64_t cdev_flags;
	uint32_t debounce_us;
	int direction;
	bool requested;
	bool shared;
	bool transitioning;
	bool cdev_flags_valid;
};

struct gpio_core_data{
	spinlock lock;
	struct gpio_line_state*lines;
	void*cdev;
	void*bus;
	bool staged;
	bool publish_requested;
	bool draining;
	bool removing;
};

struct gpio_line_snapshot{
	char name[GPIO_LINE_LABEL_SIZE];
	char consumer[GPIO_LINE_LABEL_SIZE];
	uint64_t flags;
	uint32_t debounce_us;
	int direction;
	bool requested;
	bool flags_are_v2;
};

#define GPIO_NOTIFY_REQUESTED 1
#define GPIO_NOTIFY_RELEASED  2
#define GPIO_NOTIFY_CONFIG    3

extern int gpio_line_snapshot(gpio_chip*chip,unsigned offset,struct gpio_line_snapshot*out);
extern int gpio_line_name(gpio_chip*chip,unsigned offset,char*name,size_t size);
extern unsigned gpio_flags_to_internal(uint64_t flags);
extern uint64_t gpio_flags_from_internal(unsigned flags);
extern void gpio_line_bus_hold(gpio_chip*chip,unsigned offset,bool hold);
extern int gpio_line_set_cdev_config(gpio_chip*chip,unsigned offset,uint64_t flags,uint32_t debounce_us);
extern struct gpio_core_data*gpio_chip_core(gpio_chip*chip);
extern bool gpiochip_is_ready(gpio_chip *chip);
extern int gpio_desc_validate(gpio_desc*desc);
extern bool gpio_desc_logical_to_physical(gpio_desc*desc,bool value);
extern int gpio_desc_set_physical(gpio_desc*desc,bool value,bool direction);
extern int gpiod_request_nonotify(gpio_desc*desc,const char*label);
extern void gpiod_free_nonotify(gpio_desc*desc);
extern int gpiod_direction_input_nonotify(gpio_desc*desc);
extern int gpiod_direction_output_nonotify(gpio_desc*desc,bool value);
extern int gpiod_set_config_nonotify(gpio_desc*desc,unsigned flags);
extern int gpio_cdev_add(gpio_chip*chip);
extern int gpio_cdev_remove(gpio_chip*chip);
extern int gpio_cdev_can_remove(gpio_chip*chip);
extern void gpio_cdev_notify(gpio_chip*chip,unsigned offset,unsigned event);
extern int gpio_bus_publish(gpio_chip*chip);
extern void gpio_bus_remove(gpio_chip*chip);
extern void gpio_bus_notify(gpio_chip*chip,unsigned offset,unsigned event);
extern void gpio_line_changed(gpio_chip*chip,unsigned offset,unsigned event);

#endif

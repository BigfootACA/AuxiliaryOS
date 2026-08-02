/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _GPIO_INTERNAL_H
#define _GPIO_INTERNAL_H

#include<kernel/spinlock.h>
#include<kernel/gpio.h>

#define GPIO_LINE_LABEL_SIZE 32

struct gpio_line_state{
	char label[GPIO_LINE_LABEL_SIZE];
	unsigned users;
	unsigned flags;
	uint64_t cdev_flags;
	uint32_t debounce_us;
	int direction;
	bool requested;
	bool cdev_flags_valid;
};

struct gpio_core_data{
	spinlock lock;
	struct gpio_line_state*lines;
	void*cdev;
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

extern int gpio_line_snapshot(
	gpio_chip*chip,unsigned offset,struct gpio_line_snapshot*out
);
extern int gpio_line_set_cdev_config(
	gpio_chip*chip,unsigned offset,uint64_t flags,uint32_t debounce_us
);
extern int gpiod_request_nonotify(gpio_desc*desc,const char*label);
extern void gpiod_free_nonotify(gpio_desc*desc);
extern int gpiod_direction_input_nonotify(gpio_desc*desc);
extern int gpiod_direction_output_nonotify(gpio_desc*desc,bool value);
extern int gpiod_set_config_nonotify(gpio_desc*desc,unsigned flags);
extern int gpio_cdev_add(gpio_chip*chip);
extern int gpio_cdev_remove(gpio_chip*chip);
extern void gpio_cdev_notify(gpio_chip*chip,unsigned offset,unsigned event);

#endif

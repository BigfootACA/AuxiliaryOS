/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_DRIVERS_CONNECTIONS_GPIO_CDEV_H
#define KERNEL_DRIVERS_CONNECTIONS_GPIO_CDEV_H

#include<linux/gpio.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/connections/gpio.h>

struct gpio_chip_file;

struct gpio_cdev {
	spinlock lock;
	gpio_chip *chip;
	struct gpio_chip_file *opens;
	int index;
};

extern int gpio_line_create_v2(gpio_chip*chip,struct gpio_v2_line_request*request);
extern int gpio_line_create_v1(gpio_chip*chip,struct gpiohandle_request*request);
extern int gpio_event_create_v1(gpio_chip*chip,struct gpioevent_request*request);

#endif

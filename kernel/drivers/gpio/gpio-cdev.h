/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _GPIO_CDEV_H
#define _GPIO_CDEV_H

#include<linux/gpio.h>
#include<kernel/filesystem.h>
#include<kernel/gpio.h>

extern int gpio_line_create_v2(
	gpio_chip*chip,struct gpio_v2_line_request*request
);
extern int gpio_line_create_v1(
	gpio_chip*chip,struct gpiohandle_request*request
);
extern int gpio_event_create_v1(
	gpio_chip*chip,struct gpioevent_request*request
);

#endif

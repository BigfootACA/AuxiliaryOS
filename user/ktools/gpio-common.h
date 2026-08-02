/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KTOOLS_GPIO_COMMON_H
#define KTOOLS_GPIO_COMMON_H

#include"ktools.h"
#include<limits.h>
#include<linux/gpio.h>

typedef struct ktool_gpio_line{
	int fd;
	struct gpiochip_info chip;
	struct gpio_v2_line_info info;
}ktool_gpio_line;

typedef enum ktool_gpio_time_format{
	KTOOL_GPIO_TIME_SECONDS,
	KTOOL_GPIO_TIME_UTC,
	KTOOL_GPIO_TIME_LOCAL,
}ktool_gpio_time_format;

extern int ktool_gpio_open_chip(const char*chip);
extern int ktool_gpio_chip_info(int fd,struct gpiochip_info*info);
extern int ktool_gpio_line_info(int fd,uint32_t offset,
	struct gpio_v2_line_info*info);
extern int ktool_gpio_resolve(const char*chip,const char*line,
	bool by_name,bool strict,ktool_gpio_line*out);
extern int ktool_gpio_collect(char**names,unsigned count,const char*chip,
	bool by_name,bool strict,uint32_t*offsets,
	char display[][GPIO_MAX_NAME_SIZE],int*chipfd);
extern bool ktool_gpio_period(const char*text,uint64_t*usec);
extern bool ktool_gpio_value(const char*text,bool*value);
extern int ktool_gpio_request(int chipfd,const uint32_t*offsets,unsigned count,
	uint64_t flags,uint64_t values,const char*consumer,int*request_fd);
extern const char*ktool_gpio_bias(uint64_t flags);
extern const char*ktool_gpio_drive(uint64_t flags);
extern void ktool_gpio_print_edge(const struct gpio_v2_line_event*event,
	char display[][GPIO_MAX_NAME_SIZE],const uint32_t*offsets,unsigned count,
	const char*chip,const char*format,bool numeric,bool unquoted,
	ktool_gpio_time_format time_format,bool realtime);
extern void ktool_gpio_print_notify(const struct gpio_v2_line_info_changed*event,
	const char*chip,const char*fallback,const char*format,bool unquoted,
	ktool_gpio_time_format time_format);

#endif

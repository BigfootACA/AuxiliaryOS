/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_LM3644_H
#define KERNEL_LM3644_H
#include<kernel/connections/i2c.h>
#include<kernel/connections/gpio.h>
#include<kernel/interaction/led.h>

typedef struct lm3644{
	i2c_device bus;
	led_device led;
	gpio_desc*enable;
	gpio_desc*torch;
	gpio_desc*tx;
	delayed_work timeout;
	unsigned timeout_us;
	bool tt,stopping;
}lm3644;

extern const led_ops lm3644_ops;
extern const led_flash_ops lm3644_flash_ops;
extern void lm3644_timeout(work_struct*work);
#endif

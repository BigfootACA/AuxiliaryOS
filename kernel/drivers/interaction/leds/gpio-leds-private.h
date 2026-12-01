/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* GPIO LED provider state, shared with its teardown self test. */
#ifndef GPIO_LEDS_PRIVATE_H
#define GPIO_LEDS_PRIVATE_H
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/interaction/led.h>

typedef struct gpio_led{
	device consumer;
	gpio_desc*gpio;
	led_device led;
	char*name;
	spinlock io_lock;
	led_trigger default_trigger;
	bool registered;
	bool force_off;
	bool retain_state_suspended;
	bool retain_state_shutdown;
	bool panic_indicator;
}gpio_led;

typedef struct gpio_leds{
	device*dev;
	gpio_led*leds;
	unsigned count;
	bool notifier_registered;
	bool shutting_down;
}gpio_leds;

extern const led_ops gpio_led_ops;
extern int gpio_leds_cleanup(gpio_leds*data,bool shutdown);
#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_INTERACTION_INPUT_BUTTON_GPIO_KEYS_H
#define KERNEL_DRIVERS_INTERACTION_INPUT_BUTTON_GPIO_KEYS_H

#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/fdt.h>

typedef struct gpio_key_debounce_state{
	uint64_t changed_at;
	bool state;
	bool sample;
}gpio_key_debounce_state;

extern int gpio_keys_count_enabled(fdt tree,int parent,unsigned*out);

/*
 * Selftest only: make the next N attempts of one teardown step fail with
 * error, so the ordered teardown of docs/design/described-supplies.md 5.4 can
 * be exercised. Count 0 clears it. The steps cannot otherwise be made to fail.
 */
enum gpio_keys_test_step{
	GPIO_KEYS_TEST_WORKER_STOP,
	GPIO_KEYS_TEST_IRQ_RELEASE,
	GPIO_KEYS_TEST_INPUT_UNREGISTER,
	GPIO_KEYS_TEST_STEPS,
};
extern void gpio_keys_test_fail(enum gpio_keys_test_step step,unsigned count,int error);
extern unsigned gpio_key_debounce_update(
	gpio_key_debounce_state*state,bool sample,uint64_t now,
	unsigned debounce,bool*changed
);

#endif

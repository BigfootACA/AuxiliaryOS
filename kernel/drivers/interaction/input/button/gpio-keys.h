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
extern unsigned gpio_key_debounce_update(
	gpio_key_debounce_state*state,bool sample,uint64_t now,
	unsigned debounce,bool*changed
);

#endif

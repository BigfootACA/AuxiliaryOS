/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_GPIO_LEASE_H
#define KERNEL_DRIVERS_CONNECTIONS_GPIO_LEASE_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<linux/gpio.h>
#include<kernel/connections/gpio.h>

#define GPIO_V2_VALID_FLAGS ((1ULL<<13)-1)

struct gpio_lease_line{
	gpio_desc*desc;
	uint64_t flags;
	uint64_t last_event_ns;
	uint32_t debounce_us;
	uint32_t sequence;
	bool last;
	bool output;
};

struct gpio_lease{
	gpio_chip*chip;
	unsigned count;
	/* Its lines are releasable by the ipcbus provider teardown. */
	bool bus_session;
	struct gpio_lease_line lines[GPIO_V2_LINES_MAX];
};

typedef void(*gpio_lease_edge_fn)(void*priv,unsigned index,bool rising,
	uint64_t monotonic_ns);

extern int gpio_lease_validate_flags(uint64_t flags);
extern int gpio_lease_claim(struct gpio_lease*lease,gpio_chip*chip,
	const uint32_t*offsets,unsigned count,const char*consumer,
	const uint64_t*flags,uint64_t values,const uint32_t*debounce,
	bool bus_session);
extern void gpio_lease_release(struct gpio_lease*lease);
extern int gpio_lease_apply(struct gpio_lease*lease,const uint64_t*flags,
	uint64_t values,const uint32_t*debounce);
extern int gpio_lease_get_values(struct gpio_lease*lease,uint64_t*values);
extern int gpio_lease_set_values(struct gpio_lease*lease,uint64_t mask,
	uint64_t values);
extern int gpio_lease_poll_edges(struct gpio_lease*lease,
	gpio_lease_edge_fn emit,void*priv);
extern uint64_t gpio_lease_now_ns(void);

#endif

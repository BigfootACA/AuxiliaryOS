/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _DEVICE_OPP_PRIVATE_H
#define _DEVICE_OPP_PRIVATE_H

#include <kernel/core/driver.h>
#include <kernel/power/opp.h>
#include <kernel/power/power_domain.h>
#include <kernel/soc/clock.h>

#define DEVICE_OPP_MAX_DOMAINS 8U
#define DEVICE_OPP_MAX_ENTRIES 256U

struct device_opp_entry {
	uint64_t rate;
	uint32_t level[DEVICE_OPP_MAX_DOMAINS];
};

struct device_opp {
	device *dev;
	clk *clock;
	struct device_opp_entry *entries;
	size_t count;
	unsigned int domains;
	struct power_domain_handle *domain[DEVICE_OPP_MAX_DOMAINS];
	uint32_t restore_level[DEVICE_OPP_MAX_DOMAINS];
	uint64_t restore_rate;
	uint64_t current_rate;
	unsigned int dirty_domains;
	bool dirty_clock;
	bool recovering;
	bool closing;
	bool active;
	struct device_opp *next;
};

extern int device_opp_parse(device *dev, struct device_opp *opp);

#endif

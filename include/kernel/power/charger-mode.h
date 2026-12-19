/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_POWER_CHARGER_MODE_H
#define KERNEL_POWER_CHARGER_MODE_H

#include <stdbool.h>
#include <stdint.h>
#include <kernel/power/power_supply.h>

enum charger_source { CHARGER_UNKNOWN, CHARGER_OFFLINE, CHARGER_ONLINE };
enum charger_action { CHARGER_WAIT, CHARGER_BOOT, CHARGER_POWEROFF };

struct charger_sample {
	enum charger_source source;
	bool external, unreadable, discharging, charging, full, critical;
	unsigned capacity_sum, batteries;
};

struct charger_state {
	enum charger_source previous;
	uint64_t unplugged_ms, wake_ms;
	bool initialized, screen_on;
};

struct charger_key {
	uint64_t pressed_ms, sequence;
	uint64_t held_ms;
	bool down;
};

void charger_sample_supply(power_supply *psy, void *data);
enum charger_action charger_step(struct charger_state *state,
	const struct charger_sample *sample, const struct charger_key *key,
	bool key_changed, bool alarm, uint64_t now);
void charger_mode_run(void);
void charger_mode_thermal_trip(void);
void charger_display_update(const struct charger_sample *sample, bool on, uint64_t ms);
#endif

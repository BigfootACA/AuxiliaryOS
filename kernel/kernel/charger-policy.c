/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <kernel/power/charger-mode.h>

#define CHARGER_KEY_HOLD_MS 2000U
#define CHARGER_UNPLUG_MS 3000U
#define CHARGER_SCREEN_MS 10000U

static bool read_int(power_supply *psy, enum power_supply_property prop, int *n)
{
	union power_supply_propval value;

	if (power_supply_get_property(psy, prop, &value))
		return false;
	*n = value.intval;
	return true;
}

void charger_sample_supply(power_supply *psy, void *data)
{
	struct charger_sample *s = data;
	int value;

	if (psy->desc->type != POWER_SUPPLY_TYPE_BATTERY) {
		if (psy->desc->type < POWER_SUPPLY_TYPE_MAINS)
			return;
		s->external = true;
		if (!read_int(psy, POWER_SUPPLY_PROP_ONLINE, &value))
			s->unreadable = true;
		else if (value)
			s->source = CHARGER_ONLINE;
		return;
	}
	if (read_int(psy, POWER_SUPPLY_PROP_PRESENT, &value) && !value)
		return;
	if (read_int(psy, POWER_SUPPLY_PROP_STATUS, &value)) {
		s->charging |= value == POWER_SUPPLY_STATUS_CHARGING;
		s->full |= value == POWER_SUPPLY_STATUS_FULL;
		s->discharging |= value == POWER_SUPPLY_STATUS_DISCHARGING;
	}
	if (read_int(psy, POWER_SUPPLY_PROP_CAPACITY, &value) &&
	    value >= 0 && value <= 100) {
		s->capacity_sum += value;
		s->batteries++;
	}
	if (read_int(psy, POWER_SUPPLY_PROP_CAPACITY_LEVEL, &value))
		s->critical |= value == POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL;
	if (read_int(psy, POWER_SUPPLY_PROP_HEALTH, &value))
		s->critical |= value == POWER_SUPPLY_HEALTH_OVERHEAT ||
			       value == POWER_SUPPLY_HEALTH_DEAD;
}

enum charger_action charger_step(struct charger_state *state,
	const struct charger_sample *s, const struct charger_key *key,
	bool key_changed, bool alarm, uint64_t now)
{
	enum charger_source source = s->source;

	if (source == CHARGER_UNKNOWN) {
		if (s->external && !s->unreadable)
			source = CHARGER_OFFLINE;
		else if (s->charging || s->full)
			source = CHARGER_ONLINE;
		else if (!s->external && s->discharging)
			source = CHARGER_OFFLINE;
	}
	if (!state->initialized || source != state->previous || key_changed)
		state->wake_ms = now;
	if (!state->initialized || source != state->previous)
		state->unplugged_ms = now;
	state->previous = source;
	state->initialized = true;
	state->screen_on = now - state->wake_ms < CHARGER_SCREEN_MS;

	if (s->critical || (s->batteries && !s->capacity_sum && s->discharging) ||
	    (source == CHARGER_OFFLINE && now - state->unplugged_ms >= CHARGER_UNPLUG_MS))
		return CHARGER_POWEROFF;
	if (alarm || key->held_ms >= CHARGER_KEY_HOLD_MS ||
	    (key->down && now - key->pressed_ms >= CHARGER_KEY_HOLD_MS))
		return CHARGER_BOOT;
	return CHARGER_WAIT;
}

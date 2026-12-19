/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <kernel/tests/selftest.h>
#include <kernel/power/charger-mode.h>
#include <kernel/core/log.h>

struct fake_supply {
	int online, level, status, capacity;
};

static int fake_get(power_supply *psy, enum power_supply_property p,
		    union power_supply_propval *value)
{
	struct fake_supply *fake = psy->driver_data;

	switch (p) {
	case POWER_SUPPLY_PROP_ONLINE:
		if (fake->online < 0)
			return EIO;
		value->intval = fake->online;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		value->intval = fake->capacity;
		break;
	case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
		value->intval = fake->level;
		break;
	case POWER_SUPPLY_PROP_STATUS:
		value->intval = fake->status;
		break;
	default:
		return ENOTSUP;
	}
	return 0;
}

static int charger_policy_test(void)
{
	static const enum power_supply_property usb_props[] = { POWER_SUPPLY_PROP_ONLINE };
	static const enum power_supply_property bat_props[] = {
		POWER_SUPPLY_PROP_CAPACITY, POWER_SUPPLY_PROP_CAPACITY_LEVEL, POWER_SUPPLY_PROP_STATUS
	};
	const power_supply_desc usb_desc = {
		.type = POWER_SUPPLY_TYPE_USB, .properties = usb_props,
		.num_properties = ARRAY_SIZE(usb_props), .get_property = fake_get,
	};
	const power_supply_desc bat_desc = {
		.type = POWER_SUPPLY_TYPE_BATTERY, .properties = bat_props,
		.num_properties = ARRAY_SIZE(bat_props), .get_property = fake_get,
	};
	struct fake_supply data = { .online = 1, .capacity = 48 };
	power_supply usb = { .desc = &usb_desc, .driver_data = &data, .registered = true };
	power_supply bat = { .desc = &bat_desc, .driver_data = &data, .registered = true };
	struct charger_sample sample = { };
	struct charger_state state = { };
	struct charger_key key = { };
	static const struct {
		uint64_t ms;
		int online;
		enum charger_action expected;
		bool lit;
	} steps[] = {
		{ 0, 1, CHARGER_WAIT, true }, { 10000, 1, CHARGER_WAIT, false },
		{ 10001, 0, CHARGER_WAIT, true }, { 12999, 1, CHARGER_WAIT, true },
		{ 15000, 0, CHARGER_WAIT, true }, { 17999, -1, CHARGER_WAIT, true },
		{ 21000, -1, CHARGER_WAIT, true }, { 21001, 0, CHARGER_WAIT, true },
		{ 24001, 0, CHARGER_POWEROFF, true },
	};

	for (unsigned int i = 0; i < ARRAY_SIZE(steps); i++) {
		sample = (struct charger_sample){ };
		data.online = steps[i].online;
		charger_sample_supply(&usb, &sample);
		charger_sample_supply(&bat, &sample);
		if (sample.capacity_sum != 48 || sample.batteries != 1 ||
		    charger_step(&state, &sample, &key, false, false, steps[i].ms) != steps[i].expected ||
		    state.screen_on != steps[i].lit)
			return EIO;
	}
	sample.source = CHARGER_ONLINE;
	key.down = true;
	key.pressed_ms = 25000;
	if (charger_step(&state, &sample, &key, true, false, 26999) != CHARGER_WAIT ||
	    charger_step(&state, &sample, &key, false, false, 27000) != CHARGER_BOOT)
		return EIO;
	key.down = false;
	if (charger_step(&state, &sample, &key, true, false, 28000) != CHARGER_WAIT ||
	    charger_step(&state, &sample, &key, false, true, 28000) != CHARGER_BOOT)
		return EIO;
	key.held_ms = 2001;
	if (charger_step(&state, &sample, &key, true, false, 28500) != CHARGER_BOOT)
		return EIO;
	data.level = POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL;
	charger_sample_supply(&bat, &sample);
	if (charger_step(&state, &sample, &key, false, true, 29000) != CHARGER_POWEROFF)
		return EIO;
	log_info("charger policy selftest passed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(charger_mode, "charger-mode", "off-mode charger policy",
			 charger_policy_test, SELFTEST_DEFAULT);

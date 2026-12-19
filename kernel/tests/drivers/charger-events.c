// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../drivers/thermal/core/thermal-core.h"
#include "../fixtures/sensor-sim.h"
#include "qcom-pmic-fixture.h"
#include <kernel/core/boot.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/reboot.h>
#include <kernel/interaction/input/input.h>
#include <kernel/power/power_supply.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/rtc.h>

static void check_restart_notifier(kern_reboot_notify_data *notify)
{
	if (notify->mode != REBOOT_REBOOT_WARM || !notify->fallback ||
	    notify->priority != 0 || notify->data != NULL) {
		log_error("FAIL: unexpected charger restart notifier fields");
		return;
	}
	log_info("charger restart notifier received zero priority and null data");
}

static int charger_restart_fixture(bool has_normal)
{
	int r = charger_fixture_pon(has_normal);

	if (r)
		return r;
	return kern_reboot_notify_register(REBOOT_PRIO_EARLY, check_restart_notifier, NULL);
}

static int charger_key_fixture(bool has_normal)
{
	static input_dev keys = { .name = "charger-fixture-key" };
	int r = charger_restart_fixture(has_normal);

	if (!r)
		r = input_set_capability(&keys, EV_KEY, KEY_POWER);
	if (!r)
		r = input_register_device(&keys);
	if (r)
		return r;
	input_report_key(&keys, KEY_POWER, true);
	input_sync(&keys);
	task_msleep(100);
	input_report_key(&keys, KEY_POWER, false);
	input_sync(&keys);
	task_msleep(2300);
	log_info("charger fixture long press");
	input_report_key(&keys, KEY_POWER, true);
	input_sync(&keys);
	return 0;
}

static int charger_alarm_fixture(void)
{
	rtc_alarm alarm = { .enabled = true };
	int r = charger_restart_fixture(true);

	if (!r)
		r = rtc_read_time(&alarm.time);
	if (r)
		return r;
	alarm.time.tv_sec += 2;
	return rtc_set_alarm(&alarm);
}

static int supply_value(power_supply *psy, enum power_supply_property prop,
			union power_supply_propval *value)
{
	(void)prop;
	value->intval = __atomic_load_n((int *)psy->driver_data, __ATOMIC_ACQUIRE);
	return 0;
}

static int charger_supply_fixture(bool battery)
{
	static int reading;
	static const enum power_supply_property level = POWER_SUPPLY_PROP_CAPACITY_LEVEL;
	static const enum power_supply_property online = POWER_SUPPLY_PROP_ONLINE;
	static const power_supply_desc pack = {
		.name = "charger-test-pack", .type = POWER_SUPPLY_TYPE_BATTERY,
		.properties = &level, .num_properties = 1, .get_property = supply_value,
	};
	static const power_supply_desc usb = {
		.name = "charger-test-usb", .type = POWER_SUPPLY_TYPE_USB,
		.properties = &online, .num_properties = 1, .get_property = supply_value,
	};
	power_supply_config config = { .driver_data = &reading };
	power_supply *psy;

	reading = battery ? POWER_SUPPLY_CAPACITY_LEVEL_NORMAL : 1;
	psy = power_supply_register(NULL, battery ? &pack : &usb, &config);
	if (!psy)
		return errno;
	task_msleep(1000);
	log_info("charger fixture supply changed");
	__atomic_store_n(&reading, battery ? POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL : 0,
			 __ATOMIC_RELEASE);
	power_supply_changed(psy);
	return 0;
}

static int charger_thermal_fixture(void)
{
	static const struct sensor_channel_spec temp = {
		.type = SENSOR_TYPE_TEMPERATURE, .flags = SENSOR_CH_PROCESSED, .scale = { 1, 1 },
	};
	static struct sensor_sim sensor;
	thermal_trip trip = { .temperature = 85000, .type = THERMAL_TRIP_CRITICAL };
	thermal_zone zone = { .name = "charger-fixture", .trips = &trip, .trip_count = 1 };
	int r = sensor_sim_init(&sensor, &temp, 1);

	if (!r)
		r = sensor_sim_register(&sensor);
	if (r)
		return r;
	zone.native_sensor = sensor_channel_get_device(&sensor.sensor, 0);
	if (!zone.native_sensor)
		return ENODEV;
	sensor.raw[0] = 25000000;
	thermal_update_zone(&zone);
	if (trip.tripped)
		return EIO;
	sensor.raw[0] = 90000000;
	thermal_update_zone(&zone);
	sensor_channel_put(zone.native_sensor);
	return trip.tripped ? 0 : EIO;
}

static int charger_event_test(void)
{
	char event[32];

	if (!kernel_charger_mode() || !cmdline_get_value(event, sizeof(event), "charger_event"))
		return EINVAL;
	log_info("charger fixture injecting %s", event);
	if (!strcmp(event, "key") || !strcmp(event, "key-normal"))
		return charger_key_fixture(!strcmp(event, "key-normal"));
	if (!strcmp(event, "alarm"))
		return charger_alarm_fixture();
	if (!strcmp(event, "unplug") || !strcmp(event, "battery"))
		return charger_supply_fixture(!strcmp(event, "battery"));
	if (!strcmp(event, "thermal"))
		return charger_thermal_fixture();
	return EINVAL;
}

REGISTER_DRIVER_SELFTEST(charger_events, "charger-events", "charger input and supply events",
			 charger_event_test, SELFTEST_EXPLICIT | SELFTEST_DEFER);

// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <kernel/core/boot.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/core/reboot.h>
#include <kernel/core/spinlock.h>
#include <kernel/interaction/input/input.h>
#include <kernel/power/charger-mode.h>
#include <kernel/task/task-api.h>
#include <kernel/time/rtc.h>
#include <kernel/time/timer.h>
#include <kernel/video/bootlogo.h>

static bool thermal_shutdown;
static spinlock key_lock = spinlock_initiator;
static struct charger_key power_key;
static input_dev *pressed_device;

void charger_mode_thermal_trip(void)
{
	__atomic_store_n(&thermal_shutdown, true, __ATOMIC_RELEASE);
}

static void charger_key_event(input_dev *dev, unsigned int type, unsigned int code,
			      int value, void *data)
{
	uintn_t flags;

	(void)data;
	if (type != EV_KEY || code != KEY_POWER || (value != 0 && value != 1))
		return;
	flags = spinlock_lock_irqsave(&key_lock);
	if (value && !pressed_device) {
		pressed_device = dev;
		power_key.down = true;
		power_key.pressed_ms = timer_read_milliseconds();
		power_key.sequence++;
	} else if (!value && pressed_device == dev) {
		power_key.held_ms = MAX(power_key.held_ms,
					timer_read_milliseconds() - power_key.pressed_ms);
		pressed_device = NULL;
		power_key.down = false;
		power_key.sequence++;
	}
	spinlock_unlock_irqrestore(&key_lock, flags);
}

static void charger_key_disconnect(input_dev *dev, void *data)
{
	uintn_t flags = spinlock_lock_irqsave(&key_lock);

	(void)data;
	if (pressed_device == dev) {
		pressed_device = NULL;
		power_key.down = false;
		power_key.sequence++;
	}
	spinlock_unlock_irqrestore(&key_lock, flags);
}

static bool charger_key_match(input_dev *dev, void *data)
{
	(void)data;
	return input_test_capability(dev, EV_KEY, KEY_POWER);
}

static input_handler charger_keys = {
	.match = charger_key_match,
	.event = charger_key_event,
	.disconnect = charger_key_disconnect,
};

static void charger_input_init(void)
{
	if (kernel_charger_mode() && input_register_handler(&charger_keys))
		log_error("cannot register charger power key");
}
REGISTER_TASK_INIT(charger_input_init);

static bool charger_alarm_due(void)
{
	rtc_alarm alarm;
	struct timespec now;

	if (rtc_alarm_events())
		return true;
	if (rtc_read_alarm(&alarm))
		return false;
	return alarm.pending || (alarm.enabled && !rtc_read_time(&now) &&
				 now.tv_sec >= alarm.time.tv_sec);
}

void charger_mode_run(void)
{
	struct charger_state state = { };
	uint64_t key_sequence = 0;

	bootlogo_done();
	log_info("charger target started");
	for (;;) {
		struct charger_sample sample = { };
		struct charger_key key;
		enum charger_action action;
		bool alarm;
		uint64_t now;
		uintn_t flags;

		power_supply_for_each(charger_sample_supply, &sample);
		sample.critical |= __atomic_load_n(&thermal_shutdown, __ATOMIC_ACQUIRE);
		flags = spinlock_lock_irqsave(&key_lock);
		key = power_key;
		power_key.held_ms = 0;
		spinlock_unlock_irqrestore(&key_lock, flags);
		now = timer_read_milliseconds();
		alarm = charger_alarm_due();
		action = charger_step(&state, &sample, &key, key.sequence != key_sequence,
				      alarm, now);
		key_sequence = key.sequence;
		if (action == CHARGER_POWEROFF)
			kern_reboot(REBOOT_POWER_OFF);
		else if (action == CHARGER_BOOT)
			kern_restart_with_fallback(alarm ? "rtc" : "normal",
						   alarm ? "normal" : "rtc");
		charger_display_update(&sample, state.screen_on, now);
		task_msleep(500);
	}
}

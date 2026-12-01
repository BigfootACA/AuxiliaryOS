/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_LED_H
#define _KERNEL_LED_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/core/of.h>

typedef struct device device;
typedef struct led_device led_device;
typedef struct led_ops led_ops;
typedef struct led_flash_ops led_flash_ops;
typedef enum led_trigger led_trigger;
typedef struct led_pattern_limits led_pattern_limits;
typedef struct led_snapshot led_snapshot;

/*
 * The core's hardware pattern format: pairs, {brightness, duration} then
 * {brightness, 0}, one pair per step. A step lasts delta_t ms, at least 1.
 */
typedef struct led_pattern{
	unsigned brightness;
	unsigned delta_t;
}led_pattern;

/*
 * The patterns a device can run, in logical steps. The interval is the
 * second step's duration; the first and last steps are pauses of up to
 * max_pause_intervals intervals, rounded up to whole intervals.
 */
struct led_pattern_limits{
	unsigned max_steps;		// 0: patterns unsupported
	unsigned min_interval_ms;
	unsigned max_interval_ms;
	unsigned max_pause_intervals;
	bool uniform_intervals;		// every inner step lasts the interval
};

enum led_trigger{
	LED_TRIGGER_NONE,
	LED_TRIGGER_DEFAULT_ON,
	LED_TRIGGER_TIMER,
	LED_TRIGGER_HEARTBEAT,
	LED_TRIGGER_PATTERN,
};

struct led_ops{
	int(*set_brightness)(led_device*led,unsigned brightness);
	int(*get_brightness)(led_device*led,unsigned*brightness);
	int(*pattern_set)(led_device*led,const led_pattern*pattern,unsigned count,int repeat);
	int(*pattern_clear)(led_device*led);
	// optional: the device's pattern limits; without it patterns are unsupported
	int(*pattern_limits)(led_device*led,led_pattern_limits*limits);
};

enum led_flash_fault{
	LED_FLASH_FAULT_INPUT_VOLTAGE=BIT(0),
	LED_FLASH_FAULT_OVER_CURRENT=BIT(1),
	LED_FLASH_FAULT_SHORT_CIRCUIT=BIT(2),
	LED_FLASH_FAULT_OVER_TEMPERATURE=BIT(3),
	LED_FLASH_FAULT_TIMEOUT=BIT(4),
};

struct led_flash_ops{
	int(*set_flash_brightness)(led_device*led,unsigned microamp);
	int(*set_flash_timeout)(led_device*led,unsigned microseconds);
	int(*set_strobe)(led_device*led,bool enable);
	int(*get_strobe)(led_device*led,bool*enable);
	int(*get_fault)(led_device*led,unsigned*fault);
};

struct led_device{
	const char*name;
	device*dev;
	// the LED's own firmware node, zeroed when it has none
	of_node node;
	const led_ops*ops;
	const led_flash_ops*flash_ops;
	void*private;
	unsigned brightness;
	unsigned max_brightness;
	unsigned delay_on_ms;
	unsigned delay_off_ms;
	unsigned flash_brightness_ua;
	unsigned flash_brightness_max_ua;
	unsigned flash_timeout_us;
	unsigned flash_timeout_max_us;
	led_trigger trigger;
	mutex lock;
	// a timer or heartbeat trigger's blinking, and which step of it comes next
	delayed_work blink;
	unsigned blink_step;
	led_device*next;
	bool registered;
	bool unregistering;
	bool worker_stop;
	bool flash_strobing;
	const led_pattern*default_pattern;
	unsigned default_pattern_length;
	int default_pattern_repeat;
	// the output is unknown: a forced off failed after a failed write
	bool fault;
	// unregister has begun: no recovery runs, no step queues one
	bool teardown;
	// counts trigger changes and worker starts
	uint64_t trigger_generation;
	// counts successful led_set_pattern() calls
	uint64_t pattern_generation;
	// the last Changed snapshot's sequence
	uint64_t sequence;
	// the running pattern, in pairs, while the trigger is pattern
	led_pattern*pattern;
	unsigned pattern_count;
	int pattern_repeat;
	// ends a trigger whose worker step failed
	work_struct recovery;
	uint64_t recovery_generation;
	led_trigger recovery_trigger;
	// the published bus object, owned by the bus code
	void*ipcbus;
};

/*
 * The set state, as one Changed carries it. The pattern points into the
 * LED and stays valid only while led_trigger_lock is held.
 */
struct led_snapshot{
	uint64_t sequence;
	uint64_t monotonic_ns;
	unsigned brightness;
	bool fault;
	led_trigger trigger;
	unsigned delay_on_ms;
	unsigned delay_off_ms;
	uint64_t pattern_generation;
	const led_pattern*pattern;
	unsigned pattern_count;
	int pattern_repeat;
};

/* Fault injection for the self tests: NULL in normal operation. */
typedef struct led_test_hooks{
	// an error refuses a blink worker start
	int(*worker_start)(led_device*led);
	// a brightness change has stopped the worker, before its second check
	void(*after_stop)(led_device*led);
	// a recovery has begun, before it takes led_trigger_lock
	void(*recovery_begin)(led_device*led);
	// a Changed send holds its object reference
	void(*changed_send)(led_device*led);
}led_test_hooks;
extern led_test_hooks*led_test_hooks_active;

extern int led_device_register(led_device*led);
extern int led_device_unregister(led_device*led);
extern led_device*led_find_device(const char*name);
extern int led_set_brightness(led_device*led,unsigned brightness);
extern int led_set_brightness_manual(led_device*led,unsigned brightness);
extern int led_set_blink(led_device*led,unsigned on_ms,unsigned off_ms);
extern void led_get_blink(led_device*led,unsigned*on_ms,unsigned*off_ms);
extern int led_get_pattern_limits(led_device*led,led_pattern_limits*limits);
extern int led_get_brightness(led_device*led,unsigned*brightness);
extern int led_set_trigger(led_device*led,led_trigger trigger);
extern int led_set_pattern(led_device*led,const led_pattern*pattern,unsigned count,int repeat);
extern led_trigger led_get_trigger(led_device*led);
extern int led_flash_set_brightness(led_device*led,unsigned microamp);
extern int led_flash_set_timeout(led_device*led,unsigned microseconds);
extern int led_flash_strobe_set(led_device*led,bool enable);
extern int led_flash_strobe_get(led_device*led,bool*enable);
extern int led_flash_fault_get(led_device*led,unsigned*fault);
extern int led_trigger_from_name(const char*name,led_trigger*trigger);
extern const char*led_trigger_name(led_trigger trigger);
extern void led_ipcbus_register(led_device*led);
extern void led_ipcbus_unregister(led_device*led);
extern void led_ipcbus_changed(led_device*led,const led_snapshot*snapshot);

#endif

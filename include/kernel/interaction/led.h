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

typedef struct device device;
typedef struct led_device led_device;
typedef struct led_ops led_ops;
typedef struct led_flash_ops led_flash_ops;
typedef enum led_trigger led_trigger;

enum led_trigger{
	LED_TRIGGER_NONE,
	LED_TRIGGER_DEFAULT_ON,
	LED_TRIGGER_TIMER,
	LED_TRIGGER_HEARTBEAT,
};

struct led_ops{
	int(*set_brightness)(led_device*led,unsigned brightness);
	int(*get_brightness)(led_device*led,unsigned*brightness);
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
};

extern int led_device_register(led_device*led);
extern int led_device_unregister(led_device*led);
extern led_device*led_find_device(const char*name);
extern int led_set_brightness(led_device*led,unsigned brightness);
extern int led_get_brightness(led_device*led,unsigned*brightness);
extern int led_set_trigger(led_device*led,led_trigger trigger);
extern led_trigger led_get_trigger(led_device*led);
extern int led_flash_set_brightness(led_device*led,unsigned microamp);
extern int led_flash_set_timeout(led_device*led,unsigned microseconds);
extern int led_flash_strobe_set(led_device*led,bool enable);
extern int led_flash_strobe_get(led_device*led,bool*enable);
extern int led_flash_fault_get(led_device*led,unsigned*fault);
extern int led_trigger_from_name(const char*name,led_trigger*trigger);
extern const char*led_trigger_name(led_trigger trigger);

#endif

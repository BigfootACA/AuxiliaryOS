/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef KERNEL_DRIVERS_INTERACTION_INPUT_KEYBOARD_NANOSIC_H
#define KERNEL_DRIVERS_INTERACTION_INPUT_KEYBOARD_NANOSIC_H

#define TAG "nanosic"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/connections/gpio.h>
#include<kernel/power/regulator.h>
#include<kernel/firmware/firmware.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/led.h>
#include<kernel/core/irq.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/time/timer.h>

#define NANOSIC_CHAN_APP 0x4c
#define NANOSIC_CHAN_BOOT 0x5c

#define NANOSIC_BOOT_READ_ID 0x04
#define NANOSIC_BOOT_READ_STATUS 0x05
#define NANOSIC_BOOT_WRITE_HEADER 0x06
#define NANOSIC_BOOT_WRITE_DATA 0x07
#define NANOSIC_BOOT_START 0x08
#define NANOSIC_BOOT_RUN 0x09
#define NANOSIC_BOOT_ID 0xc8
#define NANOSIC_BOOT_FRAME_LEN 512U
#define NANOSIC_BOOT_DATA_OFF 9U
#define NANOSIC_BOOT_DATA_MAX (NANOSIC_BOOT_FRAME_LEN-NANOSIC_BOOT_DATA_OFF)
#define NANOSIC_BOOT_HDR_LEN 65U
#define NANOSIC_CHIP_ID 0x8140U
#define NANOSIC_RAM_CODE_SRC 0x2345U
#define NANOSIC_RAM_CODE_DST 0x40U

#define NANOSIC_FW_NAME "nanosic/MCU_Upgrade.bin"
#define NANOSIC_FW_IMAGE_OFF 0x7fc0U
#define NANOSIC_FW_HDR_LEN 64U
#define NANOSIC_FW_HDR_IMAGE_SIZE 48U
/* Time the ROM loader needs to take the image after START (measured: under 300 ms). */
#define NANOSIC_BOOT_START_SETTLE_MS 300U

#define NANOSIC_FRAME_LEN 68U
#define NANOSIC_FRAME_MAGIC 0x57
#define NANOSIC_FRAME_DATA_OFF 3U
#define NANOSIC_CMD_LEN 66U

#define NANOSIC_DEV_HOST 0x18
#define NANOSIC_DEV_KEYBOARD 0x38
#define NANOSIC_CMD_VERSION 0x01
#define NANOSIC_CMD_BACKLIGHT 0x23
#define NANOSIC_CMD_PM_NOTIFY 0x25
#define NANOSIC_CMD_LEDS 0x2e
#define NANOSIC_CMD_KEYPAD_STATE 0x30
#define NANOSIC_CMD_HALL_STATE 0xa1

#define NANOSIC_BACKLIGHT_MAX 100U
#define NANOSIC_LEDS_RESERVED 0xfc
#define NANOSIC_LEDS_CAPS_LOCK BIT(0)
#define NANOSIC_LED_REFRESH_MS 10000U

#define NANOSIC_ID_MIN 0x02
#define NANOSIC_ID_MAX 0x26
#define NANOSIC_ID_MOUSE 0x02
#define NANOSIC_ID_KEYBOARD 0x05
#define NANOSIC_ID_CONSUMER 0x06
#define NANOSIC_ID_TOUCHPAD 0x19
#define NANOSIC_ID_VENDOR_SHORT 0x22
#define NANOSIC_ID_VENDOR_LONG 0x23
#define NANOSIC_ID_VENDOR_TAIL1 0x24
#define NANOSIC_ID_VENDOR_TAIL2 0x26
#define NANOSIC_LEN_REST 0xff

#define NANOSIC_ATTACH_CONNECTED BIT(0)
#define NANOSIC_ATTACH_POWER BIT(1)
#define NANOSIC_ATTACH_POGO BIT(6)
#define NANOSIC_ATTACH_REPORTED \
	(NANOSIC_ATTACH_CONNECTED|NANOSIC_ATTACH_POWER|NANOSIC_ATTACH_POGO)

#define NANOSIC_TOUCH_COLLECTIONS 3U
#define NANOSIC_TOUCH_SLOTS 8U
#define NANOSIC_TOUCH_FINGER_LEN 8U
#define NANOSIC_TOUCH_FINGER_OFF 2U
#define NANOSIC_TOUCH_COUNT_OFF 26U

typedef struct nanosic nanosic;

typedef struct nanosic_touch_slot{
	int tracking_id;
	bool active;
	/* Reported to the input layer; a contact held back at the edge is active but not reported. */
	bool reported;
	bool held;
	uint16_t edge_frames;
}nanosic_touch_slot;

/* Edge bands of one keyboard model's touchpad, from its touchpad-configs entry. */
typedef struct nanosic_touch_edges{
	uint32_t left[2],right[2],top[2],bottom[2];
	uint32_t shield_frames;
	bool valid;
}nanosic_touch_edges;

typedef struct nanosic_consumer_map{
	uint16_t usage;
	uint16_t key;
}nanosic_consumer_map;

struct nanosic{
	i2c_client*client;
	device dev;
	mutex io_lock;
	mutex state_lock;
	gpio_desc*reset_gpio;
	gpio_desc*sleep_gpio;
	gpio_desc*wake_gpio;
	/* The downstream binding names its data interrupt as a GPIO. */
	gpio_desc*irq_gpio;
	bool downstream;
	regulator*vdd;
	regulator*dvdd;
	bool vdd_enabled;
	bool dvdd_enabled;
	input_dev keyboard;
	input_dev mouse;
	input_dev touchpad;
	input_dev consumer;
	input_dev status;
	input_dev wake;
	bool keyboard_registered;
	bool mouse_registered;
	bool touchpad_registered;
	bool consumer_registered;
	bool status_registered;
	bool wake_registered;
	led_device caps_led;
	led_device backlight_led;
	bool caps_led_registered;
	bool backlight_led_registered;
	task*refresh_worker;
	bool refresh_stopping;
	spinlock irq_lock;
	wait_queue irq_wait;
	spinlock attach_lock;
	wait_queue attach_wait;
	task*attach_worker;
	bool attach_stopping;
	bool attach_pending;
	bool attach_value;
	uint64_t attach_deadline_ms;
	task*irq_worker;
	unsigned irq;
	unsigned wake_irq;
	bool irq_pending;
	bool irq_stopping;
	bool irq_claimed;
	bool wake_irq_claimed;
	uint8_t rx[NANOSIC_FRAME_LEN];
	uint8_t tx[NANOSIC_BOOT_FRAME_LEN+1U];
	uint8_t modifiers;
	uint8_t keys[6];
	uint8_t mouse_buttons;
	uint16_t consumer_usage;
	nanosic_touch_slot slots[NANOSIC_TOUCH_SLOTS];
	nanosic_touch_edges edges;
	uint8_t attach_state;
	uint16_t product_id;
	uint8_t leds;
	uint8_t backlight_level;
	uint8_t last_reply_device;
	uint8_t last_reply_command;
	uint64_t command_replies;
	bool ready;
	bool removing;
	bool suspended;
};

extern const uint8_t nanosic_keyboard_map[256];
extern const nanosic_consumer_map nanosic_consumer_keys[];
extern const size_t nanosic_consumer_key_count;
extern const uint8_t nanosic_report_len[NANOSIC_ID_MAX-NANOSIC_ID_MIN+1];
extern uint16_t nanosic_get_le16(const uint8_t*p);
extern int nanosic_read_locked(nanosic*nano,uint8_t channel,uint8_t*buf,uint16_t len);
extern int nanosic_send_cmd(nanosic*nano,uint8_t device_id,uint8_t command,const uint8_t*args,uint8_t nargs);
extern int nanosic_request_firmware(nanosic*nano,const firmware**fw);
extern int nanosic_boot_firmware(nanosic*nano,const firmware*fw);
extern int nanosic_start_data_irq(nanosic*nano);
extern int nanosic_start_attach_worker(nanosic*nano);
extern int nanosic_stop_attach_worker(nanosic*nano);
extern void nanosic_attach_debounce_queue(
	uint64_t now,bool attached,bool*pending,bool*value,uint64_t*deadline
);
extern bool nanosic_attach_debounce_ready(
	uint64_t now,bool*pending,bool*value,uint64_t*deadline,bool*attached
);
extern bool nanosic_attach_report(nanosic*nano,uint8_t reported);
extern void nanosic_vendor_report(nanosic*nano,const uint8_t*report,unsigned length);
extern void nanosic_load_touchpad_edges(nanosic*nano);
extern int nanosic_start_wake_irq(nanosic*nano);
extern int nanosic_stop_irqs(nanosic*nano);
extern int nanosic_leds_send_locked(nanosic*nano);
extern int nanosic_leds_apply(nanosic*nano);
extern int nanosic_refresh_thread(void*arg);
extern int nanosic_irq_thread(void*arg);

#endif

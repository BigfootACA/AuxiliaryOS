/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic input device and event interfaces
 */

#ifndef _KERNEL_INPUT_H
#define _KERNEL_INPUT_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/spinlock.h>
#ifdef __cplusplus
extern "C"{
#endif

#define EV_SYN 0x00
#define EV_KEY 0x01
#define EV_REL 0x02
#define EV_ABS 0x03
#define EV_MSC 0x04
#define EV_SW  0x05
#define EV_LED 0x11
#define EV_MAX 0x1f

#define SYN_REPORT  0
#define SYN_DROPPED 3

#define KEY_RESERVED   0
#define KEY_ESC        1
#define KEY_1          2
#define KEY_A          30
#define KEY_ENTER      28
#define KEY_LEFTCTRL   29
#define KEY_LEFTSHIFT  42
#define KEY_SPACE      57
#define KEY_POWER      116
#define KEY_VOLUMEUP   115
#define KEY_VOLUMEDOWN 114
#define KEY_MAX        0x2ff

#define BTN_LEFT   0x110
#define BTN_RIGHT  0x111
#define BTN_MIDDLE 0x112
#define BTN_TOUCH  0x14a
#define BTN_TOOL_FINGER 0x145

#define REL_X      0x00
#define REL_Y      0x01
#define REL_WHEEL  0x08
#define REL_HWHEEL 0x06
#define REL_MAX    0x0f

#define ABS_X              0x00
#define ABS_Y              0x01
#define ABS_PRESSURE       0x18
#define ABS_MT_SLOT        0x2f
#define ABS_MT_POSITION_X  0x35
#define ABS_MT_POSITION_Y  0x36
#define ABS_MT_TRACKING_ID 0x39
#define ABS_MAX            0x3f

#define SW_LID    0x00
#define SW_TABLET_MODE 0x01
#define SW_MAX    0x10

#define MSC_SCAN 0x04
#define MSC_MAX  0x07

#define LED_NUML    0x00
#define LED_CAPSL   0x01
#define LED_SCROLLL 0x02
#define LED_MAX     0x0f

#define INPUT_PROP_POINTER  BIT(0)
#define INPUT_PROP_DIRECT   BIT(1)
#define INPUT_PROP_BUTTONPAD BIT(2)
#define INPUT_PROP_SEMI_MT  BIT(3)

#define BUS_PCI     0x01
#define BUS_USB     0x03
#define BUS_VIRTUAL 0x06
#define BUS_I2C     0x18
#define BUS_HOST    0x19
#define BUS_SPI     0x1c

#define INPUT_EVENT_QUEUE_LEN 128
#define INPUT_BITMAP_WORDS(max) (((max)+64U)/64U)

typedef struct input_dev input_dev;
typedef struct input_handler input_handler;
typedef struct input_id input_id;
typedef struct input_absinfo input_absinfo;
typedef struct input_event_data input_event_data;
typedef enum input_device_kind input_device_kind;
struct device;

enum input_device_kind{
	INPUT_DEVICE_GENERIC,
	INPUT_DEVICE_KEYBOARD,
	INPUT_DEVICE_MOUSE,
	INPUT_DEVICE_TOUCHPAD,
	INPUT_DEVICE_TOUCHSCREEN,
	INPUT_DEVICE_BUTTONS,
};

struct input_id{
	uint16_t bustype;
	uint16_t vendor;
	uint16_t product;
	uint16_t version;
};

struct input_absinfo{
	int value;
	int minimum;
	int maximum;
	int fuzz;
	int flat;
	int resolution;
};

struct input_event_data{
	uint64_t timestamp_ms;
	uint64_t sequence;
	uint16_t type;
	uint16_t code;
	int value;
};

struct input_dev{
	const char*name;
	const char*phys;
	struct device*dev;
	void*driver_data;
	void*evdev_data;
	input_id id;
	input_device_kind kind;
	uint32_t properties;
	uint64_t evbit[INPUT_BITMAP_WORDS(EV_MAX)];
	uint64_t keybit[INPUT_BITMAP_WORDS(KEY_MAX)];
	uint64_t relbit[INPUT_BITMAP_WORDS(REL_MAX)];
	uint64_t absbit[INPUT_BITMAP_WORDS(ABS_MAX)];
	uint64_t swbit[INPUT_BITMAP_WORDS(SW_MAX)];
	uint64_t mscbit[INPUT_BITMAP_WORDS(MSC_MAX)];
	uint64_t ledbit[INPUT_BITMAP_WORDS(LED_MAX)];
	input_absinfo absinfo[ABS_MAX+1];
	spinlock event_lock;
	input_event_data*events;
	unsigned event_head;
	unsigned event_count;
	uint64_t event_sequence;
	uint64_t dropped_events;
	input_dev*next;
	bool registered;
};

typedef bool(*input_match_fn)(input_dev*dev,void*data);
typedef int(*input_connect_fn)(input_dev*dev,void*data);
typedef void(*input_disconnect_fn)(input_dev*dev,void*data);
typedef void(*input_event_fn)(input_dev*dev,unsigned type,unsigned code,
	int value,void*data);

struct input_handler{
	input_match_fn match;
	input_connect_fn connect;
	input_disconnect_fn disconnect;
	input_event_fn event;
	void*data;
	input_handler*next;
	bool registered;
};

extern int input_register_device(input_dev*dev);
extern int input_unregister_device(input_dev*dev);
extern input_dev*input_find_device(const char*name);
extern int input_register_handler(input_handler*handler);
extern int input_unregister_handler(input_handler*handler);
extern int input_set_capability(input_dev*dev,unsigned type,unsigned code);
extern bool input_test_capability(input_dev*dev,unsigned type,unsigned code);
extern int input_set_abs_params(input_dev*dev,unsigned code,int minimum,
	int maximum,int fuzz,int flat,int resolution);
extern void input_event(input_dev*dev,unsigned type,unsigned code,int value);
extern void input_report_key(input_dev*dev,unsigned code,bool pressed);
extern void input_report_rel(input_dev*dev,unsigned code,int value);
extern void input_report_abs(input_dev*dev,unsigned code,int value);
extern void input_report_switch(input_dev*dev,unsigned code,bool enabled);
extern void input_report_msc(input_dev*dev,unsigned code,int value);
extern void input_sync(input_dev*dev);
extern size_t input_fetch_events(input_dev*dev,input_event_data*events,size_t count);
extern void input_flush_events(input_dev*dev);
extern void*input_get_drvdata(input_dev*dev);
extern int input_power_policy_init(void);
extern int input_selftest(void);

#ifdef __cplusplus
}
#endif
#endif

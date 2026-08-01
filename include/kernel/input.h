/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_INPUT_H
#define _KERNEL_INPUT_H
#ifdef __cplusplus
extern "C"{
#endif

typedef struct input_dev input_dev;
typedef struct input_handler input_handler;
struct device;

#define EV_SYN 0x00
#define EV_KEY 0x01
#define SYN_REPORT 0
#define KEY_POWER 0x74

struct input_dev{
	const char*name;
	struct device*dev;
	void*driver_data;
	bool registered;
};

struct input_handler{
	void(*event)(input_dev*dev,unsigned type,unsigned code,int value,void*data);
	void*data;
	input_handler*next;
	bool registered;
};

extern int input_register_device(input_dev*dev);
extern int input_unregister_device(input_dev*dev);
extern int input_register_handler(input_handler*handler);
extern int input_unregister_handler(input_handler*handler);
extern void input_event(input_dev*dev,unsigned type,unsigned code,int value);
extern void input_report_key(input_dev*dev,unsigned code,bool pressed);
extern void input_sync(input_dev*dev);
extern void*input_get_drvdata(input_dev*dev);
extern int input_power_policy_init(void);

#ifdef __cplusplus
}
#endif
#endif

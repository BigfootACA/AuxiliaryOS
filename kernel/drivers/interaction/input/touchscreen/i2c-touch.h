/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _I2C_TOUCH_H
#define _I2C_TOUCH_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/connections/i2c.h>
#include<kernel/connections/gpio.h>
#include<kernel/power/regulator.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/interaction/input/input.h>

#define TOUCH_CONTACTS 16U

typedef struct i2c_touch i2c_touch;
typedef struct touch_protocol{
	const char*name;
	const char*prefix;
	size_t private_size;
	int(*identify)(i2c_touch*ts);
	int(*start)(i2c_touch*ts);
	int(*stop)(i2c_touch*ts);
	int(*read)(i2c_touch*ts);
}touch_protocol;

struct i2c_touch{
	device*dev;
	/* The controller's DT path, its input device's phys. */
	char phys[128];
	i2c_device bus;
	const touch_protocol*protocol;
	void*chip;
	input_dev input;
	touchscreen_properties prop;
	regulator*supplies[9];
	unsigned enabled;
	gpio_desc*reset;
	unsigned irq;
	unsigned slots;
	completion event;
	task*worker;
	bool worker_started;
	bool irq_registered;
	bool input_registered;
	bool running;
	bool stopping;
	struct{uint16_t x,y,pressure;bool active;}contacts[TOUCH_CONTACTS];
};

extern int touch_read(i2c_touch*ts,const uint8_t*command,size_t length,void*data,size_t size);
extern int touch_write(i2c_touch*ts,const uint8_t*data,size_t size);
extern int touch_read8(i2c_touch*ts,uint8_t reg,void*data,size_t size);
extern int touch_write8(i2c_touch*ts,uint8_t reg,uint8_t value);
extern int touch_detect(i2c_touch*ts);
/* The "_active" pinctrl state of a controller node, or "default"; EINVAL when ambiguous. */
extern int i2c_touch_active_state(of_node*node,char*out,size_t size);
extern int touch_power(i2c_touch*ts);
extern int touch_geometry(i2c_touch*ts);
extern void touch_contact(i2c_touch*ts,unsigned slot,bool active,unsigned x,unsigned y,unsigned pressure);
extern int touch_probe(device*dev);
extern int touch_remove(device*dev);
extern const touch_protocol touch_focal,touch_ft5x46,touch_mxt,touch_st_fts,touch_rmi4;

#endif

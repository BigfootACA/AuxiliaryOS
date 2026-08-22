/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SENSORS_PMBUS_H
#define KERNEL_SENSORS_PMBUS_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/connections/i2c.h>
#include<kernel/task/sync.h>

typedef struct pmbus_device pmbus_device;

enum pmbus_register{
	PMBUS_PAGE=0x00,
	PMBUS_READ_VIN=0x88,
	PMBUS_READ_IIN=0x89,
	PMBUS_READ_VOUT=0x8b,
	PMBUS_READ_IOUT=0x8c,
	PMBUS_READ_TEMPERATURE_1=0x8d,
	PMBUS_READ_TEMPERATURE_2=0x8e,
	PMBUS_READ_TEMPERATURE_3=0x8f,
	PMBUS_READ_FAN_SPEED_1=0x90,
	PMBUS_READ_FAN_SPEED_2=0x91,
	PMBUS_READ_FAN_SPEED_3=0x92,
	PMBUS_READ_FAN_SPEED_4=0x93,
	PMBUS_READ_POUT=0x96,
	PMBUS_READ_PIN=0x97,
	PMBUS_MFR_REVISION=0x9b,
	PMBUS_VOUT_MODE=0x20,
};

struct pmbus_device{
	i2c_client*client;
	mutex lock;
	uint8_t page;
	bool page_valid;
};

extern int pmbus_init(pmbus_device*pmbus,i2c_client*client);
extern int pmbus_set_page(pmbus_device*pmbus,uint8_t page);
extern int pmbus_read_byte(pmbus_device*pmbus,uint8_t command,uint8_t*value);
extern int pmbus_write_byte(pmbus_device*pmbus,uint8_t command,uint8_t value);
extern int pmbus_read_word(pmbus_device*pmbus,uint8_t command,uint16_t*value);
extern int pmbus_write_word(pmbus_device*pmbus,uint8_t command,uint16_t value);
extern int64_t pmbus_scale_decimal(int64_t value,int exponent);
extern int64_t pmbus_scale_binary(int64_t value,int exponent);
extern int pmbus_linear11_to_micro(uint16_t raw,int64_t*value);
extern int pmbus_linear16_to_micro(uint16_t raw,int exponent,int64_t*value);

#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef INCLUDE_KERNEL_SENSORS_ADC_H
#define INCLUDE_KERNEL_SENSORS_ADC_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>

typedef struct device device;
typedef struct adc_device adc_device;
typedef struct adc_channel adc_channel;
typedef struct adc_ops adc_ops;
typedef enum adc_channel_type adc_channel_type;

enum adc_channel_type{
	ADC_CHANNEL_VOLTAGE,
	ADC_CHANNEL_TEMPERATURE,
	ADC_CHANNEL_CURRENT,
	ADC_CHANNEL_POWER,
	ADC_CHANNEL_HUMIDITY,
	ADC_CHANNEL_RESISTANCE,
};

struct adc_ops{
	int(*read_raw)(adc_device*adc,unsigned channel,uint32_t*value);
	/* Physical value: uV, mC, uA, uW, milli-percent, or ohms by type. */
	int(*read_processed)(adc_device*adc,unsigned channel,int*value);
	int(*get_type)(adc_device*adc,unsigned channel,adc_channel_type*type);
};

struct adc_device{
	const char*name;
	device*dev;
	const adc_ops*ops;
	void*private;
	unsigned channels;
	unsigned resolution;
	uint32_t reference_uv;
	adc_device*next;
	unsigned users;
	bool registered;
	bool unregistering;
};

struct adc_channel{
	adc_device*adc;
	device*consumer;
	unsigned channel;
};

extern int adc_device_register(adc_device*adc);
extern int adc_device_unregister(adc_device*adc);
extern adc_channel*adc_get(device*consumer,const char*name);
extern adc_channel*adc_get_index(device*consumer,unsigned index);
extern adc_channel*adc_get_phandle(device*consumer,const char*property,unsigned channel);
extern void adc_put(adc_channel*channel);
extern int adc_read_raw(adc_channel*channel,uint32_t*value);
extern int adc_read_uv(adc_channel*channel,uint32_t*value);
extern int adc_read_processed(adc_channel*channel,int*value);
extern int adc_get_type(adc_channel*channel,adc_channel_type*type);

#endif

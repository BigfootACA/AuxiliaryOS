/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SENSORS_IIO_H
#define KERNEL_SENSORS_IIO_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct iio_device iio_device;
typedef struct iio_channel iio_channel;
typedef struct iio_info iio_info;

enum iio_channel_type{
	IIO_CHAN_VOLTAGE,
	IIO_CHAN_CURRENT,
	IIO_CHAN_POWER,
	IIO_CHAN_ACCEL,
	IIO_CHAN_ANGLVEL,
	IIO_CHAN_MAGN,
	IIO_CHAN_LIGHT,
	IIO_CHAN_TEMP,
	IIO_CHAN_PRESSURE,
	IIO_CHAN_HUMIDITY,
	IIO_CHAN_TIMESTAMP,
};

enum iio_channel_modifier{
	IIO_MOD_NONE,
	IIO_MOD_X,
	IIO_MOD_Y,
	IIO_MOD_Z,
};

enum iio_info_mask{
	IIO_CHAN_INFO_RAW=1,
	IIO_CHAN_INFO_SCALE=2,
	IIO_CHAN_INFO_SAMP_FREQ=3,
};

enum iio_value_type{
	IIO_VAL_INT=1,
	IIO_VAL_INT_PLUS_MICRO=2,
};

struct iio_channel{
	enum iio_channel_type type;
	enum iio_channel_modifier modifier;
	unsigned channel;
	uint32_t address;
	bool signed_data;
	bool big_endian;
};

struct iio_info{
	int(*read_raw)(
		iio_device*device,const iio_channel*channel,
		int*value,int*value2,long mask
	);
	int(*write_raw)(
		iio_device*device,const iio_channel*channel,
		int value,int value2,long mask
	);
};

struct iio_device{
	const char*name;
	device*dev;
	const iio_info*info;
	const iio_channel*channels;
	unsigned num_channels;
	void*private;
	mutex lock;
	iio_device*next;
	unsigned index;
	unsigned users;
	bool registered;
	bool unregistering;
	bool devfs_registered;
};

extern int iio_device_register(iio_device*device);
extern int iio_device_unregister(iio_device*device);
#ifdef CONFIG_SELFTEST
/* Called while a removal holds no lock. */
extern void(*iio_selftest_unregister_window)(void);
#endif
extern int iio_read_raw(
	iio_device*device,unsigned channel,int*value,int*value2,long mask
);
extern int iio_write_raw(
	iio_device*device,unsigned channel,int value,int value2,long mask
);

#endif

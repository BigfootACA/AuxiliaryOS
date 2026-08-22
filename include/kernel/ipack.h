/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IndustryPack carrier and mezzanine device interfaces.
 */

#ifndef _KERNEL_IPACK_H
#define _KERNEL_IPACK_H

#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/driver.h>

#ifdef __cplusplus
extern "C"{
#endif

#define IPACK_ID_VERSION_INVALID 0x00U
#define IPACK_ID_VERSION_1       0x01U
#define IPACK_ID_VERSION_2       0x02U
#define IPACK_ANY_FORMAT         0xFFU
#define IPACK_ANY_ID             0xFFFFFFFFU

#define IPACK1_VENDOR_ID_SBS            0xF0U
#define IPACK1_DEVICE_ID_SBS_OCTAL_232 0x22U
#define IPACK1_DEVICE_ID_SBS_OCTAL_422 0x2AU
#define IPACK1_DEVICE_ID_SBS_OCTAL_485 0x48U

typedef enum ipack_space ipack_space;
typedef struct ipack_region ipack_region;
typedef struct ipack_bus_ops ipack_bus_ops;
typedef struct ipack_bus ipack_bus;
typedef struct ipack_device ipack_device;
typedef struct ipack_device_id ipack_device_id;
typedef struct ipack_driver ipack_driver;
typedef bool(*ipack_irq_handler)(void*arg);

enum ipack_space{
	IPACK_IO_SPACE,
	IPACK_ID_SPACE,
	IPACK_INT_SPACE,
	IPACK_MEM8_SPACE,
	IPACK_MEM16_SPACE,
	IPACK_SPACE_COUNT,
};

struct ipack_region{
	uint64_t physical;
	void*address;
	size_t length;
};

struct ipack_bus_ops{
	int(*request_irq)(ipack_device*dev,ipack_irq_handler handler,void*arg);
	int(*free_irq)(ipack_device*dev);
	int(*get_clockrate)(ipack_device*dev);
	int(*set_clockrate)(ipack_device*dev,int megahertz);
	int(*get_error)(ipack_device*dev);
	int(*get_timeout)(ipack_device*dev);
	int(*reset_timeout)(ipack_device*dev);
};

struct ipack_bus{
	device*parent;
	unsigned number;
	unsigned slots;
	const ipack_bus_ops*ops;
	void*private_data;
	ipack_device*devices;
	ipack_bus*next;
};

struct ipack_device{
	ipack_bus*bus;
	device*parent;
	unsigned slot;
	ipack_region region[IPACK_SPACE_COUNT];
	uint8_t*id;
	size_t id_avail;
	uint32_t id_vendor;
	uint32_t id_device;
	uint8_t id_format;
	bool id_crc_correct;
	bool speed_8mhz;
	bool speed_32mhz;
	const ipack_driver*driver;
	void*driver_data;
	ipack_device*next;
};

struct ipack_device_id{
	uint8_t format;
	uint32_t vendor;
	uint32_t device;
};

struct ipack_driver{
	const char*name;
	const ipack_device_id*id_table;
	int(*probe)(ipack_device*dev);
	void(*remove)(ipack_device*dev);
	ipack_driver*next;
};

#define IPACK_DEVICE(_format,_vendor,_device) \
	{.format=(_format),.vendor=(_vendor),.device=(_device)}

extern ipack_bus*ipack_bus_register(
	device*parent,unsigned slots,const ipack_bus_ops*ops,void*private_data
);
extern int ipack_bus_unregister(ipack_bus*bus);
extern int ipack_driver_register(ipack_driver*driver);
extern int ipack_driver_unregister(ipack_driver*driver);
extern ipack_device*ipack_device_create(
	ipack_bus*bus,unsigned slot,const ipack_region*regions
);
extern int ipack_device_destroy(ipack_device*dev);
extern int ipack_request_irq(
	ipack_device*dev,ipack_irq_handler handler,void*arg
);
extern int ipack_free_irq(ipack_device*dev);

#ifdef __cplusplus
}
#endif
#endif

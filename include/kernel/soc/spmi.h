/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * System Power Management Interface (SPMI) controller API.
 */

#ifndef _KERNEL_SPMI_H
#define _KERNEL_SPMI_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#ifdef __cplusplus
extern "C"{
#endif

#define SPMI_NAME_SIZE              64
#define SPMI_MAX_SLAVE_ID           16
#define SPMI_DEFAULT_MAX_TRANSFER   8

#define SPMI_CMD_EXT_WRITE          0x00
#define SPMI_CMD_RESET              0x10
#define SPMI_CMD_SLEEP              0x11
#define SPMI_CMD_SHUTDOWN           0x12
#define SPMI_CMD_WAKEUP             0x13
#define SPMI_CMD_AUTHENTICATE       0x14
#define SPMI_CMD_MSTR_READ          0x15
#define SPMI_CMD_MSTR_WRITE         0x16
#define SPMI_CMD_TRANSFER_OWNERSHIP 0x1a
#define SPMI_CMD_DDB_MASTER_READ    0x1b
#define SPMI_CMD_DDB_SLAVE_READ     0x1c
#define SPMI_CMD_EXT_READ           0x20
#define SPMI_CMD_EXT_WRITEL         0x30
#define SPMI_CMD_EXT_READL          0x38
#define SPMI_CMD_WRITE              0x40
#define SPMI_CMD_READ               0x60
#define SPMI_CMD_ZERO_WRITE         0x80

typedef struct spmi_controller spmi_controller;
typedef struct spmi_controller_ops spmi_controller_ops;
typedef struct spmi_device spmi_device;

struct spmi_controller_ops{
	int(*command)(spmi_controller*controller,uint8_t opcode,uint8_t sid);
	int(*read)(
		spmi_controller*controller,uint8_t opcode,uint8_t sid,
		uint16_t address,uint8_t*buffer,size_t length
	);
	int(*write)(
		spmi_controller*controller,uint8_t opcode,uint8_t sid,
		uint16_t address,const uint8_t*buffer,size_t length
	);
	int(*masked_write)(
		spmi_controller*controller,uint8_t sid,uint16_t address,
		const uint8_t*value,const uint8_t*mask,size_t length
	);
	/* Optional: false skips a peripheral assigned to another EE. */
	bool(*address_owned)(
		spmi_controller*controller,uint8_t sid,uint16_t address
	);
	/* A separate read channel can observe a peripheral without owning it. */
	bool(*address_observable)(
		spmi_controller*controller,uint8_t sid,uint16_t address
	);
};

struct spmi_controller{
	char name[SPMI_NAME_SIZE];
	unsigned id;
	device*dev;
	of_node node;
	const spmi_controller_ops*ops;
	void*private;
	spmi_controller*next;
	spinlock lock;
	size_t max_transfer;
	bool registered;
};

struct spmi_device{
	device*dev;
	spmi_controller*controller;
	of_node node;
	uint8_t sid;
	bool observer;
	uint16_t observed_page;
	void*private;
};

extern int spmi_controller_register(spmi_controller*controller);
extern int spmi_controller_unregister(spmi_controller*controller);
extern spmi_controller*spmi_controller_find(fdt tree,int node);
extern int spmi_device_init(device*dev,spmi_device*out);
/* Composite drivers resolve each peripheral from their resources or match data. */
extern int spmi_device_init_at(device*dev,spmi_device*out,uint16_t address);

/* The observer is restricted to the peripheral's 256 byte register page. */
extern int spmi_device_observe(device*dev,spmi_device*out);
extern int spmi_command(spmi_device*dev,uint8_t opcode);
extern int spmi_read(spmi_device*dev,uint16_t address,void*buffer,size_t length);
extern int spmi_write(
	spmi_device*dev,uint16_t address,const void*buffer,size_t length
);
extern int spmi_update_bits(
	spmi_device*dev,uint16_t address,uint8_t mask,uint8_t value
);
extern int spmi_bulk_update_bits(
	spmi_device*dev,uint16_t address,const void*mask,const void*value,
	size_t length
);

#ifdef __cplusplus
}
#endif
#endif

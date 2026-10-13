/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_AMBA_H
#define _KERNEL_AMBA_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>

#ifdef __cplusplus
extern "C"{
#endif

#define AMBA_NR_IRQS 9U
#define AMBA_CID 0xb105f00dU
#define CORESIGHT_CID 0xb105900dU

typedef struct device device;
typedef struct clk clk;
typedef struct reset_control reset_control;
typedef struct amba_id amba_id;
typedef struct amba_device amba_device;

/*
 * CoreSight class components can share a peripheral ID.  DEVARCH and
 * DEVTYPE then form the architectural part of the match key.
 */
struct amba_id{
	uint32_t id;
	uint32_t mask;
	uint32_t devarch;
	uint32_t devarch_mask;
	uint32_t devtype;
	const void*data;
};

struct amba_device{
	device*dev;
	uint8_t*base;
	size_t size;
	clk*pclk;
	reset_control*reset;
	const amba_id*id;
	uint32_t periphid;
	uint32_t cid;
	uint32_t devarch;
	uint32_t devtype;
	unsigned irqs[AMBA_NR_IRQS];
	irq_type irq_types[AMBA_NR_IRQS];
	unsigned num_irqs;
	unsigned power_count;
	spinlock lock;
	bool reset_deasserted;
	bool initialized;
};

extern int amba_device_init(
	amba_device*adev,device*dev,const amba_id*ids,size_t id_count
);
extern int amba_device_cleanup(amba_device*adev);
extern int amba_device_power_get(amba_device*adev);
extern int amba_device_power_put(amba_device*adev);

#ifdef __cplusplus
}
#endif
#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_KEXEC_ARM64_GIC_V3_RETIREMENT_PRIVATE_H
#define KERNEL_KEXEC_ARM64_GIC_V3_RETIREMENT_PRIVATE_H

#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/kexec.h>
#include<kernel/core/irq-retirement.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/dma.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<platform.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include"../../drivers/soc/intc/gic-v3/gic-v3-internal.h"
#include"../../drivers/soc/intc/gic-v3-its/gic-v3-its-internal.h"

#define GIC_RETIRE_REDIST_LIMIT 512U
#define GIC_RETIRE_ITS_LIMIT 32U
#define GIC_RETIRE_POLL_LIMIT 1000000U
#define GIC_RETIRE_CMD_STALLED 1ULL

typedef struct gic_v3_retirement{
	unsigned refs;
	irq_domain*primary;
	device*controller;
	void*dist;
	unsigned spis;
	unsigned espis;
	unsigned eppis;
	unsigned redistributor_count;
	unsigned its_count;
	bool memory_stopped;
	void*redistributors[GIC_RETIRE_REDIST_LIMIT];
	bool virtual_lpis[GIC_RETIRE_REDIST_LIMIT];
	void*its_bases[GIC_RETIRE_ITS_LIMIT];
	device*its_devices[GIC_RETIRE_ITS_LIMIT];
}gic_v3_retirement;

extern int gic_v3_retirement_collect(gic_v3_retirement*context);
extern int gic_v3_retirement_drain(const gic_v3_retirement*context);
extern int gic_v3_retirement_stop_memory(gic_v3_retirement*context);
extern int gic_v3_retirement_stop_irqs(const irq_retirement_state*state);

#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_STORAGE_MMC_BCM2711_EMMC2_H
#define KERNEL_DRIVERS_STORAGE_MMC_BCM2711_EMMC2_H

#include <defines.h>
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <kernel/core/spinlock.h>
#include <kernel/storage/mmc.h>

typedef struct clk clk;
typedef struct bcm2711_emmc2 bcm2711_emmc2;

struct bcm2711_emmc2{
	uint8_t*base;
	clk*clock;
	uint32_t input_hz;
	uint32_t sd_clock_hz;
	unsigned min_clock;
	mmc_host host;
	spinlock state_lock;
	mmc_request*mrq;
	mmc_command*cmd;
	uint8_t*buffer;
	size_t total;
	size_t position;
	unsigned irq;
	bool active;
	bool stop_command;
	bool wait_busy;
	bool broken_cd;
};

extern bool bcm2711_emmc2_irq(unsigned irq,void*arg);
extern int bcm2711_emmc2_prepare(bcm2711_emmc2*d);
extern const mmc_host_ops bcm2711_emmc2_ops;

#endif

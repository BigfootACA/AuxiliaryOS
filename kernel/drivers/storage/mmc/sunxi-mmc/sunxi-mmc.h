/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_STORAGE_MMC_SUNXI_MMC_SUNXI_MMC_H
#define KERNEL_DRIVERS_STORAGE_MMC_SUNXI_MMC_SUNXI_MMC_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/reset.h>
#include<kernel/storage/mmc.h>

typedef struct sunxi_idma_desc sunxi_idma_desc;
typedef struct sunxi_mmc sunxi_mmc;
typedef struct sunxi_mmc_cfg sunxi_mmc_cfg;

struct sunxi_mmc_cfg{
	unsigned idma_size_bits;
	unsigned desc_shift;
	bool phase_clocks;
	bool can_calibrate;
	bool mask_data0;
	bool new_timings;
};

struct sunxi_idma_desc{
	uint32_t config;
	uint32_t size;
	uint32_t buf;
	uint32_t next;
};

struct sunxi_mmc{
	uint8_t*base;
	unsigned irq;
	irq_type irq_type;
	clk*ahb;
	clk*mmc;
	clk*output;
	clk*sample;
	reset_control*reset;
	regulator*vmmc;
	regulator*vqmmc;
	gpio_desc*cd_gpio;
	gpio_desc*wp_gpio;
	uint64_t clock_rate;
	const sunxi_mmc_cfg*cfg;
	sunxi_idma_desc*desc;
	dma_addr_t desc_dma;
	dma_addr_t data_dma;
	mmc_request*request;
	size_t data_len;
	uint32_t int_sum;
	uint32_t idma_sum;
	uint32_t done_mask;
	uint32_t sdio_imask;
	bool mapped;
	bool writing;
	bool wait_dma;
	bool vmmc_enabled;
	bool vqmmc_enabled;
	bool non_removable;
	bool broken_cd;
	bool disable_wp;
	bool irq_registered;
	bool irq_enabled;
	spinlock lock;
	mmc_host host;
};

extern int sunxi_mmc_reset(sunxi_mmc*d);
extern bool sunxi_mmc_irq(unsigned irq,void*arg);
extern void sunxi_mmc_disable_supplies(sunxi_mmc*d);
extern int sunxi_mmc_set_ios(mmc_host*host,unsigned clock,unsigned width,bool power);
extern int sunxi_mmc_set_signal_voltage(mmc_host*host,mmc_signal_voltage voltage);
extern const mmc_host_ops sunxi_mmc_ops;

#endif

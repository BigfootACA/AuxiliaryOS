/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_STORAGE_MMC_DWCMSHC_DWCMSHC_H
#define KERNEL_DRIVERS_STORAGE_MMC_DWCMSHC_DWCMSHC_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <list.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/mm/mmio.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/core/kernel.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/time/timer.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/storage/mmc.h>
#include <kernel/soc/dma.h>
#include <kernel/connections/gpio.h>
#include <kernel/power/regulator.h>
#include <kernel/soc/reset.h>
#include <kernel/core/regmap.h>
#include <kernel/soc/phy.h>
#include <kernel/soc/clock.h>
#include <platform.h>

#define DWCMSHC_ADMA_DESCS 256U
#define DWCMSHC_ADMA_MAX 65536U
#define DWCMSHC_CLOCK_TIMEOUT_MS 750U
#define DWCMSHC_MAX_CLOCKS 5U
#define DWCMSHC_MAX_RESETS 5U
#define DWCMSHC_TIMEOUT 1000000U

typedef struct dwcmshc dwcmshc;
typedef struct dwcmshc_cfg dwcmshc_cfg;

typedef enum dwcmshc_type{
	DWCMSHC_GENERIC,
	DWCMSHC_RK3568,
	DWCMSHC_RK3576,
	DWCMSHC_RK3588,
	DWCMSHC_CV18XX,
	DWCMSHC_TH1520,
	DWCMSHC_SG2042,
	DWCMSHC_EIC7700,
	DWCMSHC_K230_EMMC,
	DWCMSHC_K230_SDIO,
	DWCMSHC_HPE_GSC,
	DWCMSHC_ARASAN,
}dwcmshc_type;

struct dwcmshc_cfg{
	dwcmshc_type type;
	unsigned revision;
	bool rockchip;
	bool arasan;
	bool fixed_1v8;
	bool require_all_clocks;
	bool v4_mode;
};

typedef struct dwcmshc_adma_desc{
	uint16_t command;
	uint16_t length;
	uint32_t address_low;
	uint32_t address_high;
	uint32_t reserved;
}cdecl_attr_packed dwcmshc_adma_desc;

struct dwcmshc{
	uint8_t *base;
	const dwcmshc_cfg *cfg;
	clk *clocks[DWCMSHC_MAX_CLOCKS];
	reset_control *resets[DWCMSHC_MAX_RESETS];
	phy *external_phy;
	clk_hw cardclock_hw;
	clk_hw *cardclock_hws[1];
	clk_provider cardclock_provider;
	char *cardclock_name;
	unsigned clock_enabled;
	unsigned reset_count;
	regulator *vmmc;
	regulator *vqmmc;
	gpio_desc *cd_gpio;
	gpio_desc *wp_gpio;
	dwcmshc_adma_desc *adma;
	dma_addr_t adma_dma;
	dma_addr_t data_dma;
	mmc_request *request;
	size_t data_length;
	size_t pio_position;
	uint64_t core_hz;
	uint32_t caps;
	uint32_t sdio_irq_mask;
	uint32_t vendor_area1;
	uint32_t vendor_area2;
	uint32_t status_sum;
	uint32_t done_mask;
	unsigned irq;
	unsigned descriptor_size;
	unsigned descriptor_count;
	uint8_t txclk_tapnum;
	bool adma64;
	bool v4_mode;
	bool using_dma;
	bool mapped;
	bool writing;
	bool non_removable;
	bool broken_cd;
	bool disable_wp;
	bool powered;
	bool fixed_1v8;
	bool phy_initialized;
	bool phy_powered;
	bool cardclock_hw_registered;
	bool cardclock_provider_registered;
	spinlock lock;
	mmc_host host;
};

static inline uint8_t dwc_read8(dwcmshc *d,unsigned reg)
{
	return mmio_read8(d->base+reg);
}

static inline uint16_t dwc_read16(dwcmshc *d,unsigned reg)
{
	return mmio_read16(d->base+reg);
}

static inline uint32_t dwc_read32(dwcmshc *d,unsigned reg)
{
	return mmio_read32(d->base+reg);
}

static inline void dwc_write8(dwcmshc *d,unsigned reg,uint8_t value)
{
	mmio_write8(d->base+reg,value);
}

static inline void dwc_write16(dwcmshc *d,unsigned reg,uint16_t value)
{
	mmio_write16(d->base+reg,value);
}

static inline void dwc_write32(dwcmshc *d,unsigned reg,uint32_t value)
{
	mmio_write32(d->base+reg,value);
}

extern bool dwc_dt_bool(device *dev,const char *name);
extern int dwc_optional_gpio(device *dev,const char *name,gpio_desc **out);
extern int dwc_optional_regulator(device *dev,const char *name,regulator **out);
extern int dwc_reset_controller(dwcmshc *d,uint8_t mask);
extern int dwc_toggle_resets(dwcmshc *d);
extern int dwc_set_power(dwcmshc *d,bool on);
extern int dwc_enable_clock_control(dwcmshc *d,uint16_t value);
extern int dwc_generic_set_clock(dwcmshc *d,unsigned clock);
extern int dwc_rockchip_dll(dwcmshc *d,unsigned clock);
extern int dwc_set_ios(mmc_host *host,unsigned clock,unsigned width,bool power);
extern int dwc_get_cd(mmc_host *host);
extern int dwc_get_ro(mmc_host *host);
extern int dwc_card_busy(mmc_host *host);
extern int dwc_enable_sdio_irq(mmc_host *host,bool enable);
extern int dwc_set_signal_voltage(mmc_host *host,mmc_signal_voltage voltage);
extern bool dwc_irq(unsigned irq,void *arg);
extern const mmc_host_ops dwc_ops;
extern void dwc_variant_after_reset(dwcmshc *d);
extern int dwc_variant_syscon(dwcmshc *d);
extern int dwc_get_clocks(dwcmshc *d);
extern int dwc_arasan_register_clock(dwcmshc *d);
extern int dwc_arasan_unregister_clock(dwcmshc *d);
extern int dwc_get_resets(dwcmshc *d);
extern void dwc_release(dwcmshc *d);
extern int dwc_arasan_syscon(dwcmshc *d);

#endif

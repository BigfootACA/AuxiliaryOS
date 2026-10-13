/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip DesignWare MMC card-state, reset, SDIO, and voltage operations. */

#include "dw-mmc-rockchip.h"

#include <kernel/core/kernel.h>

#define DWMMC_RST_N 0x078U
#define DWMMC_INT_SDIO BIT(24)
#define DWMMC_UHS_18V BIT(0)
#define DWMMC_RST_HWACTIVE BIT(0)

int rk_dw_card_busy(mmc_host *host)
{
	rk_dwmmc *d=container_of(host,rk_dwmmc,host);

	return !!(rk_dw_read(d,DWMMC_STATUS)&DWMMC_STATUS_BUSY);
}

int rk_dw_hw_reset(mmc_host *host)
{
	rk_dwmmc *d=container_of(host,rk_dwmmc,host);
	uint32_t reset;
	int r;

	if((r=rk_dw_reset_bits(d,DWMMC_CTRL_DMA_RESET|DWMMC_CTRL_FIFO_RESET)))return r;
	reset=rk_dw_read(d,DWMMC_RST_N)&~DWMMC_RST_HWACTIVE;
	rk_dw_write(d,DWMMC_RST_N,reset);
	usleep(1);
	rk_dw_write(d,DWMMC_RST_N,reset|DWMMC_RST_HWACTIVE);
	usleep(200);
	return 0;
}

int rk_dw_enable_sdio_irq(mmc_host *host,bool enable)
{
	rk_dwmmc *d=container_of(host,rk_dwmmc,host);
	uint32_t mask;
	uintn_t flags=spinlock_lock_irqsave(&d->lock);

	d->sdio_imask=enable?DWMMC_INT_SDIO:0;
	mask=rk_dw_read(d,DWMMC_INTMASK);
	if(enable)mask|=DWMMC_INT_SDIO;
	else mask&=~DWMMC_INT_SDIO;
	rk_dw_write(d,DWMMC_INTMASK,mask);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

int rk_dw_set_signal_voltage(mmc_host *host,mmc_signal_voltage voltage)
{
	rk_dwmmc *d=container_of(host,rk_dwmmc,host);
	uint32_t uhs;
	uintn_t flags;
	int r=0;

	if(d->vqmmc){
		if(voltage==MMC_SIGNAL_VOLTAGE_120)
			r=regulator_set_voltage(d->vqmmc,1100000,1300000);
		else if(voltage==MMC_SIGNAL_VOLTAGE_180)
			r=regulator_set_voltage(d->vqmmc,1700000,1950000);
		else if(voltage==MMC_SIGNAL_VOLTAGE_330)
			r=regulator_set_voltage(d->vqmmc,2700000,3600000);
		else r=EINVAL;
	}else if(voltage==MMC_SIGNAL_VOLTAGE_120)return EINVAL;
	if(r)return r;
	flags=spinlock_lock_irqsave(&d->lock);
	uhs=rk_dw_read(d,DWMMC_UHS_REG);
	if(voltage==MMC_SIGNAL_VOLTAGE_330)uhs&=~DWMMC_UHS_18V;
	else uhs|=DWMMC_UHS_18V;
	rk_dw_write(d,DWMMC_UHS_REG,uhs);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

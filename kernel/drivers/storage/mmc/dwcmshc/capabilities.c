/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* DWC MSHC card-state, SDIO interrupt, and signal-voltage operations. */

#include "dwcmshc.h"

#define SDHCI_PRESENT_STATE 0x24U
#define SDHCI_INT_ENABLE 0x34U
#define SDHCI_SIGNAL_ENABLE 0x38U
#define SDHCI_HOST_CONTROL2 0x3eU
#define SDHCI_DATA_0_LEVEL BIT(20)
#define SDHCI_INT_CARD_INT BIT(8)
#define SDHCI_CTRL_VDD_180 BIT(3)

int dwc_card_busy(mmc_host *host)
{
	dwcmshc *d=container_of(host,dwcmshc,host);

	return !(dwc_read32(d,SDHCI_PRESENT_STATE)&SDHCI_DATA_0_LEVEL);
}

int dwc_enable_sdio_irq(mmc_host *host,bool enable)
{
	dwcmshc *d=container_of(host,dwcmshc,host);
	uint32_t mask;
	uintn_t flags=spinlock_lock_irqsave(&d->lock);

	d->sdio_irq_mask=enable?SDHCI_INT_CARD_INT:0;
	mask=dwc_read32(d,SDHCI_INT_ENABLE);
	if(enable)mask|=SDHCI_INT_CARD_INT;
	else mask&=~SDHCI_INT_CARD_INT;
	dwc_write32(d,SDHCI_INT_ENABLE,mask);
	mask=dwc_read32(d,SDHCI_SIGNAL_ENABLE);
	if(enable)mask|=SDHCI_INT_CARD_INT;
	else mask&=~SDHCI_INT_CARD_INT;
	dwc_write32(d,SDHCI_SIGNAL_ENABLE,mask);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

int dwc_set_signal_voltage(mmc_host *host,mmc_signal_voltage voltage)
{
	dwcmshc *d=container_of(host,dwcmshc,host);
	uint16_t control;
	uintn_t flags;
	int r=0;

	if(d->fixed_1v8)return voltage==MMC_SIGNAL_VOLTAGE_180?0:EINVAL;
	if(d->vqmmc){
		if(voltage==MMC_SIGNAL_VOLTAGE_120)
			r=regulator_set_voltage(d->vqmmc,1100000,1300000);
		else if(voltage==MMC_SIGNAL_VOLTAGE_180)
			r=regulator_set_voltage(d->vqmmc,1700000,1950000);
		else if(voltage==MMC_SIGNAL_VOLTAGE_330)
			r=regulator_set_voltage(d->vqmmc,2700000,3600000);
		else r=EINVAL;
	}else if(voltage!=MMC_SIGNAL_VOLTAGE_330)return EINVAL;
	if(r)return r;
	if(voltage==MMC_SIGNAL_VOLTAGE_120)return 0;
	flags=spinlock_lock_irqsave(&d->lock);
	control=dwc_read16(d,SDHCI_HOST_CONTROL2);
	if(voltage==MMC_SIGNAL_VOLTAGE_180)control|=SDHCI_CTRL_VDD_180;
	else control&=~SDHCI_CTRL_VDD_180;
	dwc_write16(d,SDHCI_HOST_CONTROL2,control);
	control=dwc_read16(d,SDHCI_HOST_CONTROL2);
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(voltage==MMC_SIGNAL_VOLTAGE_180)return control&SDHCI_CTRL_VDD_180?0:EAGAIN;
	return control&SDHCI_CTRL_VDD_180?EAGAIN:0;
}

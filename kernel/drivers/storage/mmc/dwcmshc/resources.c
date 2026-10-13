/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synopsys DesignWare Cores Mobile Storage Host Controller resources. */

#include "dwcmshc.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/core/regmap.h>

#define SDHCI_POWER_CONTROL 0x29U

static const char *const dwcmshc_clock_names[DWCMSHC_MAX_CLOCKS]={
	"core",
	"bus",
	"axi",
	"block",
	"timer",
};

static const char *const dwcmshc_reset_names[DWCMSHC_MAX_RESETS]={
	"core",
	"bus",
	"axi",
	"block",
	"timer",
};

int dwc_get_clocks(dwcmshc *d)
{
	static const char *const arasan_clock_names[2]={"clk_xin","clk_ahb"};
	const char *const *names=d->cfg->arasan?arasan_clock_names:dwcmshc_clock_names;
	unsigned count=d->cfg->arasan?2U:DWCMSHC_MAX_CLOCKS;
	int r;

	for(unsigned i=0;i<count;i++){
		errno=0;
		d->clocks[i]=clk_get_optional(d->host.dev,names[i]);
		if(!d->clocks[i]){
			if(i==0||d->cfg->require_all_clocks||d->cfg->arasan)return errno?:EPROBE_DEFER;
			if(errno!=ENODEV&&errno!=ENOENT&&errno)return errno;
			errno=0;
			continue;
		}
		if((r=clk_prepare_enable(d->clocks[i])))return r;
		d->clock_enabled|=BIT(i);
	}
	d->core_hz=clk_get_rate(d->clocks[0]);
	return 0;
}

static uint64_t dwc_arasan_cardclock_rate(clk_hw *hw,uint64_t parent_rate)
{
	dwcmshc *d=hw?hw->private:NULL;

	(void)parent_rate;
	return d?d->host.ios_clock:0;
}

static const clk_ops dwc_arasan_cardclock_ops={
	.recalc_rate=dwc_arasan_cardclock_rate,
};

int dwc_arasan_register_clock(dwcmshc *d)
{
	int r;

	if(!d->cfg->arasan)return 0;
	d->cardclock_name=of_read_string(&d->host.dev->of,"clock-output-names",NULL);
	if(!d->cardclock_name){
		d->cardclock_name=strdup(d->host.dev->id);
		if(!d->cardclock_name)return ENOMEM;
	}
	d->cardclock_hw=(clk_hw){
		.name=d->cardclock_name,
		.ops=&dwc_arasan_cardclock_ops,
		.private=d,
	};
	if((r=clk_hw_register(&d->cardclock_hw)))return r;
	d->cardclock_hw_registered=true;
	d->cardclock_hws[0]=&d->cardclock_hw;
	d->cardclock_provider=(clk_provider){
		.dev=d->host.dev,
		.clocks=d->cardclock_hws,
		.num_clocks=1,
		.clock_cells=0,
	};
	if((r=clk_provider_register(&d->cardclock_provider)))return r;
	d->cardclock_provider_registered=true;
	return 0;
}

int dwc_arasan_unregister_clock(dwcmshc *d)
{
	int r;

	if(d->cardclock_provider_registered){
		if((r=clk_provider_unregister(&d->cardclock_provider)))return r;
		d->cardclock_provider_registered=false;
	}
	if(d->cardclock_hw_registered){
		if((r=clk_hw_unregister(&d->cardclock_hw)))return r;
		d->cardclock_hw_registered=false;
	}
	free(d->cardclock_name);
	d->cardclock_name=NULL;
	return 0;
}

int dwc_get_resets(dwcmshc *d)
{
	static const char *const eic_names[4]={"axi","phy","prstn","txrx"};
	const char *const *names=dwcmshc_reset_names;
	unsigned count=d->cfg->type==DWCMSHC_EIC7700?4U:DWCMSHC_MAX_RESETS;

	for(unsigned i=0;i<count;i++){
		errno=0;
		d->resets[i]=reset_control_get_optional(d->host.dev,d->cfg->type==DWCMSHC_EIC7700?eic_names[i]:names[i]);
		if(!d->resets[i]&&errno)return errno;
		if(d->resets[i])d->reset_count++;
	}
	if(d->reset_count)return dwc_toggle_resets(d);
	return 0;
}

void dwc_release(dwcmshc *d)
{
	if(d->phy_powered){
		phy_power_off(d->external_phy);
		d->phy_powered=false;
	}
	if(d->phy_initialized){
		phy_exit(d->external_phy);
		d->phy_initialized=false;
	}
	if(d->external_phy){
		phy_put(d->external_phy);
		d->external_phy=NULL;
	}
	if(dwc_arasan_unregister_clock(d))dev_warn(d->host.dev,"failed to unregister Arasan card clock");
	if(d->powered){
		dwc_write8(d,SDHCI_POWER_CONTROL,0);
		if(d->vqmmc)(void)regulator_disable(d->vqmmc);
		if(d->vmmc)(void)regulator_disable(d->vmmc);
		d->powered=false;
	}
	if(d->adma)dma_free_coherent(d->host.dev,DWCMSHC_ADMA_DESCS*sizeof(*d->adma),d->adma,d->adma_dma);
	if(d->wp_gpio){
		gpiod_free(d->wp_gpio);
		gpiod_put(d->wp_gpio);
	}
	if(d->cd_gpio){
		gpiod_free(d->cd_gpio);
		gpiod_put(d->cd_gpio);
	}
	if(d->vqmmc)regulator_put(d->vqmmc);
	if(d->vmmc)regulator_put(d->vmmc);
	for(unsigned i=0;i<DWCMSHC_MAX_RESETS;i++)if(d->resets[i]){
		(void)reset_control_assert(d->resets[i]);
		reset_control_put(d->resets[i]);
	}
	for(unsigned i=0;i<DWCMSHC_MAX_CLOCKS;i++)if(d->clocks[i]){
		if(d->clock_enabled&BIT(i))clk_disable_unprepare(d->clocks[i]);
		clk_put(d->clocks[i]);
	}
}

int dwc_arasan_syscon(dwcmshc *d)
{
	regmap *grf;
	uint64_t rate;
	uint32_t mhz;
	int r;

	if(!of_is_compatible(&d->host.dev->of,"rockchip,rk3399-sdhci-5.1"))return 0;
	grf=syscon_regmap_lookup_by_phandle(d->host.dev,"arasan,soc-ctl-syscon");
	if(!grf)return errno?:EPROBE_DEFER;
	/* CORECFG_CLOCKMULTIPLIER=0; CORECFG_BASECLKFREQ=clk_xin MHz. */
	if((r=regmap_write(grf,0xf02cU,0x00ff0000U)))return r;
	rate=clk_get_rate(d->clocks[0]);
	mhz=(uint32_t)MIN(rate/1000000ULL,255ULL);
	return regmap_write(grf,0xf000U,0xff000000U|(mhz<<8));
}

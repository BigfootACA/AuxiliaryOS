/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner SD/MMC card-clock, phase, and supply sequencing. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include "sunxi-mmc.h"

#define SDXC_CLKCR 0x04U
#define SDXC_WIDTH 0x0cU
#define SDXC_CMDR 0x18U
#define SDXC_RINTR 0x38U
#define SDXC_SDIO_INTERRUPT BIT(16)
#define SDXC_CARD_CLOCK_ON BIT(16)
#define SDXC_LOW_POWER_ON BIT(17)
#define SDXC_MASK_DATA0 BIT(31)
#define SDXC_WIDTH1 0
#define SDXC_WIDTH4 1
#define SDXC_WIDTH8 2
#define SDXC_WAIT_PRE_OVER BIT(13)
#define SDXC_UPCLK_ONLY BIT(21)
#define SDXC_START BIT(31)
#define SDXC_SD_NTSR 0x5cU
#define SDXC_2X_TIMING_MODE BIT(31)
#define SDXC_SAMP_DL 0x144U
#define SDXC_CAL_DL_SW_EN BIT(7)
#define SDXC_TIMEOUT 1000000U
#define SDXC_CLOCK_TIMEOUT_MS 750U

static inline uint32_t sunxi_mmc_read(sunxi_mmc*d,unsigned offset){
	return mmio_read32(d->base+offset);
}

static inline void sunxi_mmc_write(sunxi_mmc*d,unsigned offset,uint32_t value){
	mmio_write32(d->base+offset,value);
}

static int sunxi_mmc_clock_onoff(sunxi_mmc*d,bool on){
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+SDXC_CLOCK_TIMEOUT_MS:0;
	unsigned spins=SDXC_TIMEOUT;
	uint32_t value=sunxi_mmc_read(d,SDXC_CLKCR);
	int r=0;
	value&=~(SDXC_CARD_CLOCK_ON|SDXC_LOW_POWER_ON|SDXC_MASK_DATA0);
	if(on)value|=SDXC_CARD_CLOCK_ON;
	if(d->cfg->mask_data0)value|=SDXC_MASK_DATA0;
	sunxi_mmc_write(d,SDXC_CLKCR,value);
	sunxi_mmc_write(d,SDXC_CMDR,SDXC_START|SDXC_UPCLK_ONLY|SDXC_WAIT_PRE_OVER);
	while(sunxi_mmc_read(d,SDXC_CMDR)&SDXC_START){
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--)){
			r=ETIMEDOUT;
			break;
		}
		cpu_relax();
	}
	sunxi_mmc_write(d,SDXC_RINTR,sunxi_mmc_read(d,SDXC_RINTR)&~SDXC_SDIO_INTERRUPT);
	if(d->cfg->mask_data0){
		value=sunxi_mmc_read(d,SDXC_CLKCR)&~SDXC_MASK_DATA0;
		sunxi_mmc_write(d,SDXC_CLKCR,value);
	}
	return r;
}

void sunxi_mmc_disable_supplies(sunxi_mmc*d){
	if(d->vqmmc_enabled){
		(void)regulator_disable(d->vqmmc);
		d->vqmmc_enabled=false;
	}
	if(d->vmmc_enabled){
		(void)regulator_disable(d->vmmc);
		d->vmmc_enabled=false;
	}
}

static int sunxi_mmc_enable_supplies(sunxi_mmc*d){
	int r;
	if(d->vmmc&&!d->vmmc_enabled){
		if((r=regulator_enable(d->vmmc))!=0)return r;
		d->vmmc_enabled=true;
	}
	if(d->vqmmc&&!d->vqmmc_enabled){
		if((r=regulator_enable(d->vqmmc))!=0){
			sunxi_mmc_disable_supplies(d);
			return r;
		}
		d->vqmmc_enabled=true;
	}
	return 0;
}

static int sunxi_mmc_set_phases(sunxi_mmc*d,uint64_t rate){
	unsigned output,sample;
	int r;
	if(!d->output||!d->sample)return 0;
	if(rate<=400000)output=180,sample=180;
	else if(rate<=25000000)output=180,sample=75;
	else if(rate<=52000000)output=90,sample=120;
	else return ERANGE;
	if((r=clk_set_phase(d->output,(int)output))!=0)return r;
	if((r=clk_set_phase(d->sample,(int)sample))!=0){
		(void)clk_set_phase(d->output,180);
		return r;
	}
	return 0;
}

static int sunxi_mmc_restore_clock(sunxi_mmc*d,uint64_t old_rate,uint32_t old_clkcr,bool was_on){
	uint32_t old_div=(old_clkcr&0xffU)+1U;
	int r;
	if((r=clk_set_rate(d->mmc,old_rate))!=0)return r;
	d->clock_rate=clk_get_rate(d->mmc);
	if(!d->clock_rate)return EIO;
	sunxi_mmc_write(d,SDXC_CLKCR,old_clkcr&~SDXC_CARD_CLOCK_ON);
	if((r=sunxi_mmc_set_phases(d,d->clock_rate/old_div))!=0)return r;
	return was_on?sunxi_mmc_clock_onoff(d,true):0;
}

int sunxi_mmc_set_ios(mmc_host*host,unsigned clock,unsigned width,bool power){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	bool had_vmmc=d->vmmc_enabled,had_vqmmc=d->vqmmc_enabled;
	uint32_t old_clkcr=sunxi_mmc_read(d,SDXC_CLKCR);
	bool was_on=(old_clkcr&SDXC_CARD_CLOCK_ON)!=0;
	uint64_t old_rate=clk_get_rate(d->mmc),card_rate;
	int64_t rounded;
	uint32_t value,div;
	int cleanup,r;
	if(power&&(r=sunxi_mmc_enable_supplies(d))!=0)return r;
	if((r=sunxi_mmc_clock_onoff(d,false))!=0)goto fail_supplies;
	if(!power){
		sunxi_mmc_disable_supplies(d);
		return 0;
	}
	if(!clock)return 0;
	if(width==8)value=SDXC_WIDTH8;
	else if(width==4)value=SDXC_WIDTH4;
	else value=SDXC_WIDTH1;
	sunxi_mmc_write(d,SDXC_WIDTH,value);
	rounded=clk_round_rate(d->mmc,clock);
	if(rounded<0){
		r=(int)-rounded;
		goto fail_clock;
	}
	if(!rounded){
		r=ERANGE;
		goto fail_clock;
	}
	if((r=clk_set_rate(d->mmc,(uint64_t)rounded))!=0)goto fail_clock;
	d->clock_rate=clk_get_rate(d->mmc);
	if(!d->clock_rate){
		r=EIO;
		goto fail_clock;
	}
	div=(uint32_t)((d->clock_rate+clock-1U)/clock);
	if(!div)div=1;
	if(div>256){
		r=ERANGE;
		goto fail_clock;
	}
	value=(sunxi_mmc_read(d,SDXC_CLKCR)&~0xffU)|(div-1U);
	sunxi_mmc_write(d,SDXC_CLKCR,value);
	if(d->cfg->new_timings){
		value=sunxi_mmc_read(d,SDXC_SD_NTSR)|SDXC_2X_TIMING_MODE;
		sunxi_mmc_write(d,SDXC_SD_NTSR,value);
	}
	if(d->cfg->can_calibrate)sunxi_mmc_write(d,SDXC_SAMP_DL,SDXC_CAL_DL_SW_EN);
	card_rate=d->clock_rate/div;
	if((r=sunxi_mmc_set_phases(d,card_rate))!=0)goto fail_clock;
	if((r=sunxi_mmc_clock_onoff(d,true))==0)return 0;
fail_clock:
	cleanup=sunxi_mmc_restore_clock(d,old_rate,old_clkcr,was_on);
	if(cleanup)r=cleanup;
fail_supplies:
	if(!had_vqmmc&&d->vqmmc_enabled){
		(void)regulator_disable(d->vqmmc);
		d->vqmmc_enabled=false;
	}
	if(!had_vmmc&&d->vmmc_enabled){
		(void)regulator_disable(d->vmmc);
		d->vmmc_enabled=false;
	}
	return r;
}

int sunxi_mmc_set_signal_voltage(mmc_host*host,mmc_signal_voltage voltage){
	sunxi_mmc*d=container_of(host,sunxi_mmc,host);
	if(!d->vqmmc)return voltage==MMC_SIGNAL_VOLTAGE_330?0:EINVAL;
	if(voltage==MMC_SIGNAL_VOLTAGE_120)
		return regulator_set_voltage(d->vqmmc,1100000,1300000);
	if(voltage==MMC_SIGNAL_VOLTAGE_180)
		return regulator_set_voltage(d->vqmmc,1700000,1950000);
	if(voltage==MMC_SIGNAL_VOLTAGE_330)
		return regulator_set_voltage(d->vqmmc,2700000,3600000);
	return EINVAL;
}

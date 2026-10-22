/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Allwinner H616 PWM controller, based on Linux pwm-sun20i.c.
 */

#define TAG "sun20i-pwm"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/pwm.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/clock.h>
#include<platform.h>

#define SUN20I_PWM_CLK_CFG(ch)          (0x20U+(((ch)>>1U)*4U))
#define SUN20I_PWM_CLK_SRC_MASK         (3U<<7)
#define SUN20I_PWM_CLK_SRC_APB          BIT(7)
#define SUN20I_PWM_CLK_BYPASS(ch)       BIT(((ch)&1U)+5U)
#define SUN20I_PWM_CLK_GATE             BIT(4)
#define SUN20I_PWM_CLK_DIV_MASK         0x0fU
#define SUN20I_PWM_CLK_DIV_MAX          8U
#define SUN20I_PWM_ENABLE               0x40U
#define SUN20I_PWM_ENABLE_CH(ch)        BIT(ch)
#define SUN20I_PWM_CONTROL(ch)          (0x60U+(ch)*0x20U)
#define SUN20I_PWM_CONTROL_ACTIVE       BIT(8)
#define SUN20I_PWM_PRESCALE_MASK        0xffU
#define SUN20I_PWM_PERIOD(ch)           (0x64U+(ch)*0x20U)
#define SUN20I_PWM_MAX_CHANNELS         16U
#define SUN20I_PWM_DEFAULT_CHANNELS     8U
#define SUN20I_PWM_COUNTER_SIZE         65536U
#define SUN20I_PWM_NSEC_PER_SEC         1000000000ULL

typedef struct sun20i_pwm{
	device*dev;
	uint8_t*base;
	size_t length;
	clk*bus_clock;
	clk*hosc_clock;
	clk*apb_clock;
	reset_control*reset;
	uint64_t hosc_rate;
	uint64_t apb_rate;
	mutex lock;
	pwm_device pwms[SUN20I_PWM_MAX_CHANNELS];
	pwm_chip chip;
	unsigned clocks_enabled;
	bool reset_deasserted;
}sun20i_pwm;

static inline uint32_t sun20i_pwm_read(sun20i_pwm*pwm,unsigned reg){
	return mmio_read32(pwm->base+reg);
}

static inline void sun20i_pwm_write(
	sun20i_pwm*pwm,unsigned reg,uint32_t value
){
	mmio_write32(pwm->base+reg,value);
}

static uint64_t sun20i_ns_to_cycles(uint64_t ns,uint64_t rate){
#if defined(HAVE_uint128_t)
	uint128_t value=(uint128_t)ns*rate/SUN20I_PWM_NSEC_PER_SEC;
	return value>UINT64_MAX?UINT64_MAX:(uint64_t)value;
#else
	uint64_t seconds=ns/SUN20I_PWM_NSEC_PER_SEC;
	uint64_t remainder=ns%SUN20I_PWM_NSEC_PER_SEC;
	if(seconds&&rate>UINT64_MAX/seconds)return UINT64_MAX;
	return seconds*rate+(remainder*rate)/SUN20I_PWM_NSEC_PER_SEC;
#endif
}

static uint64_t sun20i_cycles_to_ns(
	uint64_t cycles,uint64_t scale,uint64_t rate
){
	if(!rate)return UINT64_MAX;
#if defined(HAVE_uint128_t)
	uint128_t value=(uint128_t)cycles*scale*SUN20I_PWM_NSEC_PER_SEC;
	value=(value+rate-1U)/rate;
	return value>UINT64_MAX?UINT64_MAX:(uint64_t)value;
#else
	if(scale&&cycles>UINT64_MAX/scale)return UINT64_MAX;
	cycles*=scale;
	if(cycles>UINT64_MAX/SUN20I_PWM_NSEC_PER_SEC)return UINT64_MAX;
	return (cycles*SUN20I_PWM_NSEC_PER_SEC+rate-1U)/rate;
#endif
}

static int sun20i_pwm_lock(sun20i_pwm*pwm){
	int r;
	do{
		r=mutex_lock(&pwm->lock);
	}while(r==EINTR);
	return r;
}

static int sun20i_pwm_get_state(
	pwm_chip*chip,pwm_device*device,pwm_state*state
){
	sun20i_pwm*pwm=container_of(chip,sun20i_pwm,chip);
	uint32_t cfg,control,period,enable;
	uint64_t rate,scale;
	unsigned div,prescale,whole,active;
	int r;
	if(unlikely(!pwm||!device||!state||device->hwpwm>=chip->npwm))
		return EINVAL;
	if((r=sun20i_pwm_lock(pwm))!=0)return r;
	cfg=sun20i_pwm_read(pwm,SUN20I_PWM_CLK_CFG(device->hwpwm));
	control=sun20i_pwm_read(pwm,SUN20I_PWM_CONTROL(device->hwpwm));
	period=sun20i_pwm_read(pwm,SUN20I_PWM_PERIOD(device->hwpwm));
	enable=sun20i_pwm_read(pwm,SUN20I_PWM_ENABLE);
	mutex_unlock(&pwm->lock);
	div=cfg&SUN20I_PWM_CLK_DIV_MASK;
	if(div>SUN20I_PWM_CLK_DIV_MAX)div=SUN20I_PWM_CLK_DIV_MAX;
	rate=(cfg&SUN20I_PWM_CLK_SRC_MASK)?pwm->apb_rate:pwm->hosc_rate;
	if(!rate)return EIO;
	if(cfg&SUN20I_PWM_CLK_BYPASS(device->hwpwm)){
		state->period_ns=(SUN20I_PWM_NSEC_PER_SEC+rate-1U)/rate;
		state->duty_cycle_ns=state->period_ns/2U;
		state->enabled=!!(enable&SUN20I_PWM_ENABLE_CH(device->hwpwm));
		state->polarity_inversed=false;
		return 0;
	}
	prescale=(control&SUN20I_PWM_PRESCALE_MASK)+1U;
	whole=((period>>16)&0xffffU)+1U;
	active=period&0xffffU;
	if(active>whole)active=whole;
	scale=(uint64_t)prescale<<div;
	state->period_ns=sun20i_cycles_to_ns(whole,scale,rate);
	state->duty_cycle_ns=sun20i_cycles_to_ns(active,scale,rate);
	state->enabled=!!(enable&SUN20I_PWM_ENABLE_CH(device->hwpwm));
	state->polarity_inversed=!(control&SUN20I_PWM_CONTROL_ACTIVE);
	return state->period_ns==UINT64_MAX?ERANGE:0;
}

static int sun20i_pwm_apply(
	pwm_chip*chip,pwm_device*device,const pwm_state*state
){
	sun20i_pwm*pwm=container_of(chip,sun20i_pwm,chip);
	uint32_t cfg,control,enable,period;
	uint64_t rate,cycles,scaled,duty_cycles;
	unsigned channel,neighbor,div=0,prescale=0,whole,active;
	bool neighbor_enabled,use_apb=false,bypass=false;
	int r;
	if(
		unlikely(
			!pwm||!device||!state||!state->period_ns||
			state->duty_cycle_ns>state->period_ns||device->hwpwm>=chip->npwm
		)
	)
		return EINVAL;
	channel=device->hwpwm;
	neighbor=channel^1U;
	if((r=sun20i_pwm_lock(pwm))!=0)return r;
	enable=sun20i_pwm_read(pwm,SUN20I_PWM_ENABLE);
	cfg=sun20i_pwm_read(pwm,SUN20I_PWM_CLK_CFG(channel));
	neighbor_enabled=neighbor<chip->npwm&&
		!!(enable&SUN20I_PWM_ENABLE_CH(neighbor));
	if(neighbor_enabled){
		use_apb=!!(cfg&SUN20I_PWM_CLK_SRC_MASK);
		rate=use_apb?pwm->apb_rate:pwm->hosc_rate;
		div=cfg&SUN20I_PWM_CLK_DIV_MASK;
		if(div>SUN20I_PWM_CLK_DIV_MAX){
			r=ERANGE;
			goto out;
		}
		cycles=sun20i_ns_to_cycles(state->period_ns,rate);
		if(!cycles){
			r=ERANGE;
			goto out;
		}
		bypass=cycles==1U;
	}else{
		rate=pwm->hosc_rate;
		cycles=sun20i_ns_to_cycles(state->period_ns,rate);
		if(!cycles){
			use_apb=true;
			rate=pwm->apb_rate;
			cycles=sun20i_ns_to_cycles(state->period_ns,rate);
			if(cycles<=1U){
				r=ERANGE;
				goto out;
			}
		}else if(cycles==1U)bypass=true;
		if(!bypass)for(div=0;div<=SUN20I_PWM_CLK_DIV_MAX;div++){
			scaled=cycles>>div;
			if(!scaled)continue;
			prescale=(unsigned)((scaled-1U)/SUN20I_PWM_COUNTER_SIZE);
			if(prescale<=SUN20I_PWM_PRESCALE_MASK)break;
		}
		if(!bypass&&div>SUN20I_PWM_CLK_DIV_MAX){
			r=ERANGE;
			goto out;
		}
		cfg&=~(SUN20I_PWM_CLK_SRC_MASK|SUN20I_PWM_CLK_DIV_MASK|
			SUN20I_PWM_CLK_BYPASS(channel));
		if(use_apb)cfg|=SUN20I_PWM_CLK_SRC_APB;
		if(bypass)cfg|=SUN20I_PWM_CLK_BYPASS(channel);
		else cfg|=div;
	}
	if(neighbor_enabled){
		cfg&=~SUN20I_PWM_CLK_BYPASS(channel);
		if(bypass)cfg|=SUN20I_PWM_CLK_BYPASS(channel);
	}
	if(!bypass){
		scaled=cycles>>div;
		if(!scaled){
			r=ERANGE;
			goto out;
		}
		prescale=(unsigned)((scaled-1U)/SUN20I_PWM_COUNTER_SIZE);
		if(prescale>SUN20I_PWM_PRESCALE_MASK){
			r=ERANGE;
			goto out;
		}
		whole=(unsigned)(scaled/(prescale+1U));
		if(!whole||whole>SUN20I_PWM_COUNTER_SIZE){
			r=ERANGE;
			goto out;
		}
		duty_cycles=sun20i_ns_to_cycles(state->duty_cycle_ns,rate)>>div;
		active=(unsigned)(duty_cycles/(prescale+1U));
		if(active>whole)active=whole;
		if(active>0xffffU)active=0xffffU;
		period=((whole-1U)<<16)|active;
		control=prescale&SUN20I_PWM_PRESCALE_MASK;
		if(!state->polarity_inversed)control|=SUN20I_PWM_CONTROL_ACTIVE;
	}else if(state->polarity_inversed){
		r=ENOTSUP;
		goto out;
	}
	/* All validation is complete.  Stop this channel before changing its
	 * divider/counter so a rejected state never alters live hardware. */
	if(enable&SUN20I_PWM_ENABLE_CH(channel)){
		enable&=~SUN20I_PWM_ENABLE_CH(channel);
		sun20i_pwm_write(pwm,SUN20I_PWM_ENABLE,enable);
	}
	if(state->enabled)cfg|=SUN20I_PWM_CLK_GATE;
	else if(!neighbor_enabled)cfg&=~SUN20I_PWM_CLK_GATE;
	sun20i_pwm_write(pwm,SUN20I_PWM_CLK_CFG(channel),cfg);
	if(!bypass){
		sun20i_pwm_write(pwm,SUN20I_PWM_PERIOD(channel),period);
		sun20i_pwm_write(pwm,SUN20I_PWM_CONTROL(channel),control);
	}
	if(state->enabled){
		enable|=SUN20I_PWM_ENABLE_CH(channel);
		sun20i_pwm_write(pwm,SUN20I_PWM_ENABLE,enable);
	}
	r=0;
out:
	mutex_unlock(&pwm->lock);
	return r;
}

static const pwm_ops sun20i_pwm_ops={
	.apply=sun20i_pwm_apply,
	.get_state=sun20i_pwm_get_state,
};

static void sun20i_pwm_release_clocks(sun20i_pwm*pwm){
	clk*clocks[]={pwm->bus_clock,pwm->hosc_clock,pwm->apb_clock};
	while(pwm->clocks_enabled)
		clk_disable_unprepare(clocks[--pwm->clocks_enabled]);
	clk_put(pwm->apb_clock);
	pwm->apb_clock=NULL;
	clk_put(pwm->hosc_clock);
	pwm->hosc_clock=NULL;
	clk_put(pwm->bus_clock);
	pwm->bus_clock=NULL;
}

static int sun20i_pwm_prepare_clocks(sun20i_pwm*pwm){
	clk*clocks[3];
	unsigned i;
	int r;
	if(!(pwm->bus_clock=clk_get(pwm->dev,"bus")))return errno?:EPROBE_DEFER;
	if(!(pwm->hosc_clock=clk_get(pwm->dev,"hosc"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(!(pwm->apb_clock=clk_get(pwm->dev,"apb"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	clocks[0]=pwm->bus_clock;
	clocks[1]=pwm->hosc_clock;
	clocks[2]=pwm->apb_clock;
	for(i=0;i<ARRAY_SIZE(clocks);i++){
		if((r=clk_prepare_enable(clocks[i]))!=0)goto fail;
		pwm->clocks_enabled++;
	}
	if(
		!(pwm->hosc_rate=clk_get_rate(pwm->hosc_clock))||
		!(pwm->apb_rate=clk_get_rate(pwm->apb_clock))
	){
		r=EINVAL;
		goto fail;
	}
	return 0;
fail:
	sun20i_pwm_release_clocks(pwm);
	return r;
}

static int sun20i_pwm_probe(device*dev){
	sun20i_pwm*pwm;
	uint32_t channels=SUN20I_PWM_DEFAULT_CHANNELS;
	int r,property;
	if(unlikely(!dev||!(pwm=dev->data)||!dev->res))return EINVAL;
	memzero(pwm,sizeof(*pwm));
	pwm->dev=dev;
	pwm->base=(uint8_t*)(uintptr_t)dev->res->base;
	pwm->length=dev->res->length;
	property=of_read_u32(&dev->of,"allwinner,pwm-channels",&channels);
	if(property==-FDT_ERR_NOTFOUND)channels=SUN20I_PWM_DEFAULT_CHANNELS;
	else if(property)return EINVAL;
	if(!channels||channels>SUN20I_PWM_MAX_CHANNELS)return EINVAL;
	if(pwm->length<SUN20I_PWM_PERIOD(channels-1U)+sizeof(uint32_t))
		return EINVAL;
	mutex_init(&pwm->lock,"sun20i-pwm");
	if((r=sun20i_pwm_prepare_clocks(pwm))!=0)return r;
	if(!(pwm->reset=reset_control_get(dev,NULL))){
		r=errno?:EPROBE_DEFER;
		goto fail_clocks;
	}
	if((r=reset_control_deassert(pwm->reset))!=0)goto fail_reset;
	pwm->reset_deasserted=true;
	pwm->chip=(pwm_chip){
		.name=dev->id,
		.dev=dev,
		.npwm=channels,
		.pwms=pwm->pwms,
		.ops=&sun20i_pwm_ops,
	};
	if((r=pwmchip_add(&pwm->chip))!=0)goto fail_deassert;
	dev_info(dev,"Allwinner H616 PWM (%u channels)",channels);
	return 0;
fail_deassert:
	(void)reset_control_assert(pwm->reset);
	pwm->reset_deasserted=false;
fail_reset:
	reset_control_put(pwm->reset);
	pwm->reset=NULL;
fail_clocks:
	sun20i_pwm_release_clocks(pwm);
	return r;
}

static int sun20i_pwm_remove(device*dev){
	sun20i_pwm*pwm;
	int r;
	if(unlikely(!dev||!(pwm=dev->data)))return EINVAL;
	if(pwm->chip.registered&&(r=pwmchip_remove(&pwm->chip))!=0)return r;
	if(pwm->reset_deasserted){
		(void)reset_control_assert(pwm->reset);
		pwm->reset_deasserted=false;
	}
	reset_control_put(pwm->reset);
	pwm->reset=NULL;
	sun20i_pwm_release_clocks(pwm);
	pwm->base=NULL;
	pwm->length=0;
	return 0;
}

static of_match sun20i_pwm_of_match[]={
	{"allwinner,sun50i-h616-pwm",NULL},
	{NULL,NULL},
};

static driver sun20i_pwm_driver={
	.id="sun20i-pwm",
	.name="Allwinner H616 PWM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun20i_pwm),
	.of=sun20i_pwm_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
	.probe=sun20i_pwm_probe,
	.remove=sun20i_pwm_remove,
};

REGISTER_DRIVER(sun20i_pwm_driver);

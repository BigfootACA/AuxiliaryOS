/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Broadcom BCM2835 PWM controller. */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<stddef.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/pwm.h>

#define PWM_CTL       0x00
#define PWM_RNG(n)    (0x10+(n)*0x10)
#define PWM_DAT(n)    (0x14+(n)*0x10)
#define PWM_MODE      0x80
#define PWM_POLARITY  0x10
#define PWM_ENABLE    0x01

struct bcm2835_pwm{
	uintn_t base;
	uint64_t rate;
	clk*clock;
	pwm_chip chip;
	pwm_device pwms[2];
};

static int bcm2835_pwm_apply(pwm_chip*chip,pwm_device*pwm,const pwm_state*state){
	struct bcm2835_pwm*d;
	uint64_t period,duty,rate;
	uint32_t ctl,shift;
	if(unlikely(!chip||!pwm||!state))return EINVAL;
	d=container_of(chip,struct bcm2835_pwm,chip);
	if(unlikely(!d->base))return EINVAL;
	rate=d->rate?:100000000ULL;
	if(!state->period_ns||state->duty_cycle_ns>state->period_ns)return EINVAL;
	if(state->period_ns>UINT64_MAX/rate)return EOVERFLOW;
	period=(state->period_ns*rate+500000000ULL)/1000000000ULL;
	duty=(state->duty_cycle_ns*rate+500000000ULL)/1000000000ULL;
	if(period<2||period>UINT32_MAX||duty>period)return ERANGE;
	mmio_write32((void*)(d->base+PWM_RNG(pwm->hwpwm)),(uint32_t)period);
	mmio_write32((void*)(d->base+PWM_DAT(pwm->hwpwm)),(uint32_t)duty);
	shift=pwm->hwpwm*8;
	ctl=mmio_read32((void*)(d->base+PWM_CTL));
	ctl&=~(0xffU<<shift);
	ctl|=PWM_MODE<<shift;
	if(!state->polarity_inversed)ctl&=~(PWM_POLARITY<<shift);
	else ctl|=PWM_POLARITY<<shift;
	if(state->enabled)ctl|=PWM_ENABLE<<shift;
	mmio_write32((void*)(d->base+PWM_CTL),ctl);
	return 0;
}

static const pwm_ops bcm2835_pwm_ops={
	.apply=bcm2835_pwm_apply,
};

static int bcm2835_pwm_probe(device*dev){
	struct bcm2835_pwm*d;
	uint32_t hz=100000000U;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x24))return EINVAL;
	d->base=dev->res->base;
	if(of_read_u32(&dev->of,"clock-frequency",&hz))hz=100000000U;
	d->clock=clk_get_optional(dev,NULL);
	if(d->clock){
		r=clk_prepare_enable(d->clock);
		if(r){
			clk_put(d->clock);
			d->clock=NULL;
		}else if(clk_get_rate(d->clock)){
			hz=(uint32_t)clk_get_rate(d->clock);
		}
	}
	d->rate=hz;
	d->chip=(pwm_chip){
		.name=dev->id,
		.dev=dev,
		.npwm=2,
		.pwms=d->pwms,
		.ops=&bcm2835_pwm_ops,
	};
	if((r=pwmchip_add(&d->chip))){
		if(d->clock){
			clk_disable_unprepare(d->clock);
			clk_put(d->clock);
		}
		return r;
	}
	dev_info(dev,"BCM2835 PWM controller at 0x%"FMT_HN" (%u Hz)",(uintn_t)d->base,hz);
	return 0;
}

static of_match bcm2835_pwm_of_match[]={
	{"brcm,bcm2835-pwm",NULL},
	{NULL,NULL},
};

static driver bcm2835_pwm_driver={
	.id="bcm2835-pwm",
	.name="Broadcom BCM2835 PWM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(struct bcm2835_pwm),
	.probe=bcm2835_pwm_probe,
	.of=bcm2835_pwm_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(bcm2835_pwm_driver);

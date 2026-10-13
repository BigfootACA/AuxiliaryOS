/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip PWM controller, based on Linux drivers/pwm/pwm-rockchip.c. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/pwm.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/soc/clock.h>

#define RK_PWM_TIMER_EN          BIT(0)
#define RK_PWM_OUTPUT_EN         BIT(3)
#define RK_PWM_ENABLE            BIT(0)
#define RK_PWM_CONTINUOUS        BIT(1)
#define RK_PWM_DUTY_POSITIVE     BIT(3)
#define RK_PWM_INACTIVE_POSITIVE BIT(4)
#define RK_PWM_POLARITY_MASK     (RK_PWM_DUTY_POSITIVE|RK_PWM_INACTIVE_POSITIVE)
#define RK_PWM_LOCK_EN           BIT(6)

typedef struct rockchip_pwm_regs{
	uint8_t duty;
	uint8_t period;
	uint8_t counter;
	uint8_t control;
}rockchip_pwm_regs;

typedef struct rockchip_pwm_data{
	rockchip_pwm_regs regs;
	uint8_t prescaler;
	bool supports_polarity;
	bool supports_lock;
	uint32_t enable_conf;
}rockchip_pwm_data;

typedef struct rockchip_pwm{
	device*dev;
	uint8_t*base;
	clk*clock;
	clk*pclk;
	uint64_t rate;
	const rockchip_pwm_data*variant;
	spinlock lock;
	pwm_device pwm;
	pwm_chip chip;
}rockchip_pwm;

static inline uint32_t rk_pwm_read(rockchip_pwm*d,uint8_t offset){
	return mmio_read32(d->base+offset);
}

static inline void rk_pwm_write(rockchip_pwm*d,uint8_t offset,uint32_t value){
	mmio_write32(d->base+offset,value);
}

static uint64_t rk_pwm_ns_to_ticks(rockchip_pwm*d,uint64_t ns){
#if defined(HAVE_uint128_t)
	uint128_t value=(uint128_t)d->rate*ns;
	value/=(uint64_t)d->variant->prescaler*1000000000ULL;
	return value>UINT32_MAX?UINT32_MAX:(uint64_t)value;
#else
	uint64_t divisor=(uint64_t)d->variant->prescaler*1000000000ULL;
	uint64_t seconds=ns/divisor,remainder=ns%divisor;
	if(seconds&&d->rate>UINT32_MAX/seconds)return UINT32_MAX;
	return MIN(
		seconds*d->rate+(remainder*d->rate)/divisor,
		(uint64_t)UINT32_MAX
	);
#endif
}

static uint64_t rk_pwm_ticks_to_ns(rockchip_pwm*d,uint32_t ticks){
#if defined(HAVE_uint128_t)
	uint128_t value=(uint128_t)ticks*d->variant->prescaler*1000000000ULL;
	value=(value+d->rate-1U)/d->rate;
	return value>UINT64_MAX?UINT64_MAX:(uint64_t)value;
#else
	return ((uint64_t)ticks*d->variant->prescaler*1000000000ULL+
		d->rate-1U)/d->rate;
#endif
}

static int rk_pwm_get_state(pwm_chip*chip,pwm_device*pwm,pwm_state*state){
	rockchip_pwm*d=container_of(chip,rockchip_pwm,chip);
	uint32_t control,period,duty;
	if(unlikely(!d||!pwm||!state||pwm->hwpwm||!d->rate))RET(EINVAL);
	spinlock_lock(&d->lock);
	period=rk_pwm_read(d,d->variant->regs.period);
	duty=rk_pwm_read(d,d->variant->regs.duty);
	control=rk_pwm_read(d,d->variant->regs.control);
	spinlock_unlock(&d->lock);
	state->period_ns=rk_pwm_ticks_to_ns(d,period);
	state->duty_cycle_ns=rk_pwm_ticks_to_ns(d,duty);
	state->enabled=(control&d->variant->enable_conf)==d->variant->enable_conf;
	state->polarity_inversed=d->variant->supports_polarity&&
		!(control&RK_PWM_DUTY_POSITIVE);
	return 0;
}

static int rk_pwm_apply(pwm_chip*chip,pwm_device*pwm,const pwm_state*state){
	rockchip_pwm*d=container_of(chip,rockchip_pwm,chip);
	uint32_t period,duty,control;
	bool was_enabled;
	if(unlikely(!d||!pwm||!state||pwm->hwpwm||!state->period_ns||state->duty_cycle_ns>state->period_ns))RET(EINVAL);
	period=(uint32_t)rk_pwm_ns_to_ticks(d,state->period_ns);
	duty=(uint32_t)rk_pwm_ns_to_ticks(d,state->duty_cycle_ns);
	if(!period)RET(ERANGE);
	if(duty>period)duty=period;

	spinlock_lock(&d->lock);
	control=rk_pwm_read(d,d->variant->regs.control);
	was_enabled=(control&d->variant->enable_conf)==d->variant->enable_conf;
	if(d->variant->supports_polarity&&was_enabled&&!d->variant->supports_lock&&state->polarity_inversed!=!(control&RK_PWM_DUTY_POSITIVE)){
		control&=~d->variant->enable_conf;
		rk_pwm_write(d,d->variant->regs.control,control);
	}
	if(d->variant->supports_lock){
		control|=RK_PWM_LOCK_EN;
		rk_pwm_write(d,d->variant->regs.control,control);
	}
	rk_pwm_write(d,d->variant->regs.period,period);
	rk_pwm_write(d,d->variant->regs.duty,duty);
	if(d->variant->supports_polarity){
		control&=~RK_PWM_POLARITY_MASK;
		control|=state->polarity_inversed?RK_PWM_INACTIVE_POSITIVE:
			RK_PWM_DUTY_POSITIVE;
	}
	control&=~RK_PWM_LOCK_EN;
	if(state->enabled)control|=d->variant->enable_conf;
	else control&=~d->variant->enable_conf;
	rk_pwm_write(d,d->variant->regs.control,control);
	spinlock_unlock(&d->lock);
	return 0;
}

static const pwm_ops rk_pwm_ops={
	.apply=rk_pwm_apply,
	.get_state=rk_pwm_get_state,
};

static const rockchip_pwm_data rk_pwm_v1={
	.regs={
		.duty=0x04,
		.period=0x08,
		.counter=0x00,
		.control=0x0c,
	},
	.prescaler=2,
	.enable_conf=RK_PWM_OUTPUT_EN|RK_PWM_TIMER_EN,
};
static const rockchip_pwm_data rk_pwm_v2={
	.regs={
		.duty=0x08,
		.period=0x04,
		.counter=0x00,
		.control=0x0c,
	},
	.prescaler=1,
	.supports_polarity=true,
	.enable_conf=RK_PWM_ENABLE|RK_PWM_CONTINUOUS,
};
static const rockchip_pwm_data rk_pwm_vop={
	.regs={
		.duty=0x08,
		.period=0x04,
		.counter=0x0c,
		.control=0x00,
	},
	.prescaler=1,
	.supports_polarity=true,
	.enable_conf=RK_PWM_ENABLE|RK_PWM_CONTINUOUS,
};
static const rockchip_pwm_data rk_pwm_v3={
	.regs={
		.duty=0x08,
		.period=0x04,
		.counter=0x00,
		.control=0x0c,
	},
	.prescaler=1,
	.supports_polarity=true,
	.supports_lock=true,
	.enable_conf=RK_PWM_ENABLE|RK_PWM_CONTINUOUS,
};

static of_match rk_pwm_matches[]={
	{"rockchip,rk2928-pwm",&rk_pwm_v1},
	{"rockchip,rk3036-pwm",&rk_pwm_v1},
	{"rockchip,rk3128-pwm",&rk_pwm_v2},
	{"rockchip,rk3288-pwm",&rk_pwm_v2},
	{"rockchip,rk3368-pwm",&rk_pwm_v2},
	{"rockchip,rk3399-pwm",&rk_pwm_v2},
	{"rockchip,rv1108-pwm",&rk_pwm_v2},
	{"rockchip,vop-pwm",&rk_pwm_vop},
	{"rockchip,px30-pwm",&rk_pwm_v3},
	{"rockchip,rk3308-pwm",&rk_pwm_v3},
	{"rockchip,rk3328-pwm",&rk_pwm_v3},
	{"rockchip,rk3528-pwm",&rk_pwm_v3},
	{"rockchip,rk3562-pwm",&rk_pwm_v3},
	{"rockchip,rk3568-pwm",&rk_pwm_v3},
	{"rockchip,rk3588-pwm",&rk_pwm_v3},
	{"rockchip,rv1126-pwm",&rk_pwm_v3},
	{NULL,NULL},
};

static void rk_pwm_cleanup(rockchip_pwm*d){
	if(!d)return;
	if(d->pclk&&d->pclk!=d->clock)clk_disable_unprepare(d->pclk);
	clk_put(d->pclk==d->clock?NULL:d->pclk);
	d->pclk=NULL;
	if(d->clock)clk_disable_unprepare(d->clock);
	clk_put(d->clock);
	d->clock=NULL;
}

static int rk_pwm_probe(device*dev){
	rockchip_pwm*d;
	int count,r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<0x10U))
		RET(ENODEV);
	d->dev=dev,d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->variant=dev->of.match?(const rockchip_pwm_data*)dev->of.match->data:NULL;
	if(!d->variant)RET(ENODEV);
	d->lock=(spinlock)spinlock_initiator;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	d->clock=clk_get(dev,"pwm");
	if(!d->clock){
		d->clock=clk_get_index(dev,0);
		if(!d->clock)return errno?:EPROBE_DEFER;
	}
	count=of_count_phandle_with_args(&dev->of,"clocks","#clock-cells");
	if(count<0){
		r=-count;
		goto fail;
	}
	if(count>1){
		d->pclk=clk_get(dev,"pclk");
		if(!d->pclk){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}else d->pclk=d->clock;
	if((r=clk_prepare_enable(d->clock))!=0)goto fail;
	if(d->pclk!=d->clock&&(r=clk_prepare_enable(d->pclk))!=0)goto fail;
	if(!(d->rate=clk_get_rate(d->clock))){
		r=errno?:EINVAL;
		goto fail;
	}
	d->chip=(pwm_chip){
		.name=dev->id,
		.dev=dev,
		.npwm=1,
		.pwms=&d->pwm,
		.ops=&rk_pwm_ops,
	};
	if((r=pwmchip_add(&d->chip))!=0)goto fail;
	dev_info(
		dev,"Rockchip PWM (%"FMT_U64" Hz, prescaler %u%s%s)",
		d->rate,d->variant->prescaler,
		d->variant->supports_polarity?", polarity":"",
		d->variant->supports_lock?", lock":""
	);
	return 0;
fail:
	rk_pwm_cleanup(d);
	return r;
}

static int rk_pwm_remove(device*dev){
	rockchip_pwm*d;
	int r;
	if(unlikely(!dev||!(d=dev->data)))return EINVAL;
	if(d->chip.registered&&(r=pwmchip_remove(&d->chip))!=0)return r;
	rk_pwm_cleanup(d);
	return 0;
}

static driver rk_pwm_driver={
	.id="rockchip-pwm",
	.name="Rockchip PWM controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_pwm),
	.probe=rk_pwm_probe,
	.remove=rk_pwm_remove,
	.of=rk_pwm_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(rk_pwm_driver);

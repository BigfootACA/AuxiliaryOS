/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner sun4i/sun8i PWM controller. */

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
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/pwm.h>
#include<kernel/soc/clock.h>

#define PWM_CTRL       0x00U
#define PWM_CH_PRD(n)  (0x04U+(n)*4U)
#define PWM_PRESCALE_MASK 0x0fU
#define PWM_EN          BIT(4)
#define PWM_ACTIVE      BIT(5)
#define PWM_GATE        BIT(6)
#define PWM_MODE        BIT(7)
#define PWM_PRESCALE_SHIFT 0
#define PWM_CH_SHIFT    15U
#define PWM_PRD_MASK    0xffffU
#define PWM_DUTY_MASK   0xffffU

typedef struct sun4i_pwm_data sun4i_pwm_data;
typedef struct sun4i_pwm sun4i_pwm;

struct sun4i_pwm_data{
	unsigned npwm;
	bool prescaler_bypass;
	bool direct_clock_output;
};
struct sun4i_pwm{
	uint8_t*base;
	clk*clock;
	uint64_t rate;
	sun4i_pwm_data const*variant;
	pwm_device pwm[2];
	pwm_chip chip;
};

static const unsigned sun4i_prescaler[]={120,180,240,360,480,0,0,0,
	12000,24000,36000,48000,72000,0,0,0};

static inline uint32_t pwm_read(sun4i_pwm*d,unsigned off){
	return mmio_read32(d->base+off);
}

static inline void pwm_write(sun4i_pwm*d,unsigned off,uint32_t v){
	mmio_write32(d->base+off,v);
}

static unsigned pwm_divider(sun4i_pwm*d,uint64_t period,unsigned*ticks){
	unsigned i;
	uint64_t count;
	if(d->variant->prescaler_bypass){
		count=(d->rate*period+999999999ULL)/1000000000ULL;
		if(count&&count<=65536){
			*ticks=count;
			return 1;
		}
	}
	for(i=0;i<ARRAYLEN(sun4i_prescaler);i++)if(sun4i_prescaler[i]){
		count=(d->rate*period+(uint64_t)sun4i_prescaler[i]*1000000000ULL-1)/
			((uint64_t)sun4i_prescaler[i]*1000000000ULL);
		if(count&&count<=65536){
			*ticks=count;
			return sun4i_prescaler[i];
		}
	}
	return 0;
}

static int sun4i_pwm_get_state(pwm_chip*chip,pwm_device*pwm,pwm_state*state){
	sun4i_pwm*d=container_of(chip,sun4i_pwm,chip);
	uint32_t ctrl,prd;
	unsigned div,index;
	if(unlikely(!d||!pwm||!state||pwm->hwpwm>=d->variant->npwm))RET(EINVAL);
	ctrl=pwm_read(d,PWM_CTRL);
	if(d->variant->direct_clock_output&&(ctrl&BIT(pwm->hwpwm*PWM_CH_SHIFT+PWM_MODE))){
		state->period_ns=(1000000000ULL+d->rate-1)/d->rate;
		state->duty_cycle_ns=(state->period_ns+1)/2;
		state->enabled=true;
		state->polarity_inversed=false;
		return 0;
	}
	index=(ctrl>>(pwm->hwpwm*PWM_CH_SHIFT))&PWM_PRESCALE_MASK;
	if(index==PWM_PRESCALE_MASK&&d->variant->prescaler_bypass)div=1;
	else if(index<ARRAYLEN(sun4i_prescaler))div=sun4i_prescaler[index];
	else div=0;
	if(!div||!d->rate)RET(EIO);
	prd=pwm_read(d,PWM_CH_PRD(pwm->hwpwm));
	state->period_ns=((uint64_t)((prd>>16&PWM_PRD_MASK)+1)*div*1000000000ULL+d->rate/2)/d->rate;
	state->duty_cycle_ns=((uint64_t)(prd&PWM_DUTY_MASK)*div*1000000000ULL+d->rate/2)/d->rate;
	state->enabled=(ctrl&BIT(pwm->hwpwm*PWM_CH_SHIFT+PWM_EN))!=0;
	state->polarity_inversed=(ctrl&BIT(pwm->hwpwm*PWM_CH_SHIFT+PWM_ACTIVE))==0;
	return 0;
}

static int sun4i_pwm_apply(pwm_chip*chip,pwm_device*pwm,const pwm_state*state){
	sun4i_pwm*d=container_of(chip,sun4i_pwm,chip);
	uint64_t ticks,duty;
	uint64_t direct_period;
	uint32_t ctrl,prd;
	unsigned div,index=0;
	bool direct;
	if(unlikely(!d||!pwm||!state||!state->period_ns||pwm->hwpwm>=d->variant->npwm))RET(EINVAL);
	if(state->duty_cycle_ns>state->period_ns)RET(EINVAL);
	direct_period=(1000000000ULL+d->rate-1)/d->rate;
	direct=d->variant->direct_clock_output&&state->enabled&&
		state->period_ns>=direct_period&&state->period_ns<direct_period*2&&
		state->duty_cycle_ns>=(direct_period+1)/2;
	ctrl=pwm_read(d,PWM_CTRL);
	if(direct){
		ctrl|=BIT(pwm->hwpwm*PWM_CH_SHIFT+PWM_MODE);
		pwm_write(d,PWM_CTRL,ctrl);
		return 0;
	}
	if(d->variant->direct_clock_output)
		ctrl&=~BIT(pwm->hwpwm*PWM_CH_SHIFT+PWM_MODE);
	div=pwm_divider(d,state->period_ns,(unsigned*)&ticks);
	if(!div)RET(ERANGE);
	#if defined(HAVE_uint128_t)
	duty=(uint64_t)(((uint128_t)d->rate*state->duty_cycle_ns)/
		((uint64_t)div*1000000000ULL));
	#else
	duty=(d->rate/state->period_ns)*state->duty_cycle_ns/div;
	#endif
	if(duty>ticks)duty=ticks;
	if(ticks==65536)ticks=0;
	if(duty>65535)duty=65535;
	ctrl&=~((PWM_PRESCALE_MASK|PWM_EN|PWM_ACTIVE|PWM_GATE|PWM_MODE)<<
		(pwm->hwpwm*PWM_CH_SHIFT));
	if(div==1)index=PWM_PRESCALE_MASK;
	/* The H3 has only one channel; prescaler index is selected below. */
	if(div!=1){
		unsigned i;
		for(i=0;i<ARRAYLEN(sun4i_prescaler);i++)if(sun4i_prescaler[i]==div){
			index=i;
			break;
		}
	}
	ctrl|=index<<(pwm->hwpwm*PWM_CH_SHIFT);
	if(!state->polarity_inversed)ctrl|=PWM_ACTIVE;
	if(state->enabled)ctrl|=PWM_GATE|PWM_EN;
	prd=(uint32_t)duty|((uint32_t)ticks<<16);
	pwm_write(d,PWM_CH_PRD(pwm->hwpwm),prd);
	pwm_write(d,PWM_CTRL,ctrl);
	return 0;
}

static const pwm_ops sun4i_pwm_ops={.apply=sun4i_pwm_apply,.get_state=sun4i_pwm_get_state};
static const sun4i_pwm_data sun4i_dual={.npwm=2};
static const sun4i_pwm_data sun4i_dual_bypass={.npwm=2,.prescaler_bypass=true};
static const sun4i_pwm_data sun4i_h3={.npwm=1,.prescaler_bypass=true};
static const sun4i_pwm_data sun50i_a64={.npwm=1,.prescaler_bypass=true,.direct_clock_output=true};
static const sun4i_pwm_data sun50i_h6={.npwm=2,.prescaler_bypass=true,.direct_clock_output=true};

static of_match sun4i_pwm_of_match[]={
	{"allwinner,sun4i-a10-pwm",&sun4i_dual},
	{"allwinner,sun5i-a10s-pwm",&sun4i_dual_bypass},
	{"allwinner,sun5i-a13-pwm",&sun4i_h3},
	{"allwinner,sun7i-a20-pwm",&sun4i_dual_bypass},
	{"allwinner,sun8i-h3-pwm",&sun4i_h3},
	{"allwinner,sun50i-a64-pwm",&sun50i_a64},
	{"allwinner,sun50i-h6-pwm",&sun50i_h6},
	{NULL,NULL},
};

static int sun4i_pwm_probe(device*dev){
	sun4i_pwm*d;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||dev->res->length<8))RET(ENODEV);
	d->variant=dev->of.match?(sun4i_pwm_data*)dev->of.match->data:NULL;
	if(!d->variant)RET(ENODEV);
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->clock=clk_get(dev,NULL);
	if(!d->clock)return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(d->clock))!=0)return r;
	d->rate=clk_get_rate(d->clock)?:24000000;
	d->chip=(pwm_chip){
		.name=dev->id,
		.dev=dev,
		.npwm=d->variant->npwm,
		.pwms=d->pwm,
		.ops=&sun4i_pwm_ops,
	};
	if((r=pwmchip_add(&d->chip))!=0){
		clk_disable_unprepare(d->clock);
		return r;
	}
	dev_info(
		dev,"Allwinner PWM (%u channel%s, %u Hz)",d->variant->npwm,
		d->variant->npwm==1?"":"s",(unsigned)d->rate
	);
	return 0;
}

static driver sun4i_pwm_driver={
	.id="sun4i-pwm",
	.name="Allwinner sun4i PWM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun4i_pwm),
	.probe=sun4i_pwm_probe,
	.of=sun4i_pwm_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(sun4i_pwm_driver);

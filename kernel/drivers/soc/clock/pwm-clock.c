/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * PWM-backed fixed clock, adapted from Linux clk-pwm.c.
 */

#define TAG "pwm-clock"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/pwm.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/soc/clock.h>

#define PWM_CLOCK_NSEC_PER_SEC 1000000000ULL

typedef struct pwm_clock_data{
	device*dev;
	pwm_device*pwm;
	pwm_state state;
	uint32_t fixed_rate;
	char*name;
	clk_hw hw;
	clk_hw*clock;
	clk_provider provider;
}pwm_clock_data;

static pwm_clock_data*pwm_clock_from_hw(clk_hw*hw){
	return hw?hw->private:NULL;
}

static int pwm_clock_prepare(clk_hw*hw){
	pwm_clock_data*data=pwm_clock_from_hw(hw);
	if(data&&data->pwm)return pwm_apply_state(data->pwm,&data->state);
	return EINVAL;
}

static void pwm_clock_unprepare(clk_hw*hw){
	pwm_clock_data*data=pwm_clock_from_hw(hw);
	if(data&&data->pwm)pwm_disable(data->pwm);
}

static int pwm_clock_is_enabled(clk_hw*hw){
	pwm_clock_data*data=pwm_clock_from_hw(hw);
	pwm_state state;
	int r;
	if(!data||!data->pwm)return EINVAL;
	if((r=pwm_get_state(data->pwm,&state))!=0)return r;
	return state.enabled;
}

static uint64_t pwm_clock_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	pwm_clock_data*data=pwm_clock_from_hw(hw);
	(void)parent_rate;
	return data?data->fixed_rate:0;
}

static const clk_ops pwm_clock_ops={
	.prepare=pwm_clock_prepare,
	.unprepare=pwm_clock_unprepare,
	.is_enabled=pwm_clock_is_enabled,
	.recalc_rate=pwm_clock_recalc_rate,
};

static int pwm_clock_probe(device*dev){
	pwm_clock_data*data;
	uint64_t floor_period,ceil_period;
	uint32_t rate=0;
	const char*name;
	int r;
	if(unlikely(!dev||!(data=dev->data)))return EINVAL;
	memzero(data,sizeof(*data));
	data->dev=dev;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	if(!(data->pwm=pwm_get(dev,NULL)))return errno?:EPROBE_DEFER;
	if(!data->pwm->args_valid||!data->pwm->args.period_ns){
		r=EINVAL;
		goto fail_pwm;
	}
	r=of_read_u32(&dev->of,"clock-frequency",&rate);
	if(r&&r!=ENOENT)goto fail_pwm;
	if(!rate){
		uint64_t derived=PWM_CLOCK_NSEC_PER_SEC/data->pwm->args.period_ns;
		if(!derived||derived>UINT32_MAX){
			r=ERANGE;
			goto fail_pwm;
		}
		rate=(uint32_t)derived;
	}
	floor_period=PWM_CLOCK_NSEC_PER_SEC/rate;
	ceil_period=(PWM_CLOCK_NSEC_PER_SEC+rate-1U)/rate;
	if(data->pwm->args.period_ns!=floor_period&&data->pwm->args.period_ns!=ceil_period){
		r=EINVAL;
		goto fail_pwm;
	}
	data->fixed_rate=rate;
	if((r=pwm_init_state(data->pwm,&data->state))!=0)goto fail_pwm;
	data->state.period_ns=data->pwm->args.period_ns;
	data->state.duty_cycle_ns=data->state.period_ns/2U;
	data->state.enabled=true;
	name=of_read_string(&dev->of,"clock-output-names",NULL);
	if(!(data->name=strdup(name?:dev->id))){
		r=ENOMEM;
		goto fail_pwm;
	}
	data->hw=(clk_hw){
		.name=data->name,
		.ops=&pwm_clock_ops,
		.private=data,
	};
	data->clock=&data->hw;
	if((r=clk_hw_register(data->clock))!=0)goto fail_name;
	data->provider=(clk_provider){
		.dev=dev,
		.clocks=&data->clock,
		.num_clocks=1,
		.clock_cells=0,
	};
	if((r=clk_provider_register(&data->provider))!=0)goto fail_clock;
	dev_info(dev,"PWM clock %s at %u Hz",data->name,data->fixed_rate);
	return 0;
fail_clock:
	(void)clk_hw_unregister(data->clock);
fail_name:
	free(data->name);
	data->name=NULL;
	data->clock=NULL;
fail_pwm:
	pwm_put(data->pwm);
	data->pwm=NULL;
	return r;
}

static int pwm_clock_remove(device*dev){
	pwm_clock_data*data=dev?dev->data:NULL;
	bool provider_removed=false;
	int r,restore;
	if(unlikely(!data))return EINVAL;
	if(data->provider.registered){
		if((r=clk_provider_unregister(&data->provider))!=0)return r;
		provider_removed=true;
	}
	if(data->clock&&(r=clk_hw_unregister(data->clock))!=0){
		if(provider_removed&&(restore=clk_provider_register(&data->provider))!=0)return restore;
		return r;
	}
	pwm_put(data->pwm);
	data->pwm=NULL;
	free(data->name);
	data->name=NULL;
	data->clock=NULL;
	memzero(&data->provider,sizeof(data->provider));
	return 0;
}

static of_match pwm_clock_of_match[]={
	{"pwm-clock",NULL},
	{NULL,NULL},
};

static driver pwm_clock_driver={
	.id="pwm-clock",
	.name="PWM clock",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(pwm_clock_data),
	.of=pwm_clock_of_match,
	.probe=pwm_clock_probe,
	.remove=pwm_clock_remove,
};

REGISTER_DRIVER(pwm_clock_driver);

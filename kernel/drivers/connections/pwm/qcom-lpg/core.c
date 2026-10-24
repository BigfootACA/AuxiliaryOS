/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC Light Pulse Generator and PWM controller. */

#include"qcom-lpg.h"

static const uint32_t lpg_clock_rates[]={0U,1024U,32768U,19200000U};
static const uint32_t lpg_clock_rates_hi[]={0U,1024U,32768U,19200000U,76800000U};
static const uint8_t lpg_predivs[]={1U,3U,5U,6U};
static const uint8_t lpg_resolutions[]={6U,9U};
static const uint8_t lpg_resolutions_hi[]={8U,9U,10U,11U,12U,13U,14U,15U};

int lpg_read(qcom_lpg*lpg,uint16_t address,void*data,size_t length){
	return spmi_read(&lpg->spmi,address,data,length);
}

static int lpg_write(qcom_lpg*lpg,uint16_t address,const void*data,size_t length){
	return spmi_write(&lpg->spmi,address,data,length);
}

int lpg_write_byte(qcom_lpg*lpg,uint16_t address,uint8_t value){
	return lpg_write(lpg,address,&value,1);
}

static int lpg_update(qcom_lpg*lpg,uint16_t address,uint8_t mask,uint8_t value){
	return spmi_update_bits(&lpg->spmi,address,mask,value);
}

static unsigned lpg_floor_log2(uint64_t value){
	unsigned result=0;
	while(value>1U)value>>=1,result++;
	return result;
}

static uint64_t lpg_muldiv(uint64_t value,uint32_t multiplier,uint64_t divisor){
#if defined(HAVE_uint128_t)
	uint128_t product=(uint128_t)value*multiplier;
	product/=divisor;
	return product>UINT64_MAX?UINT64_MAX:(uint64_t)product;
#else
	uint64_t quotient=value/divisor;
	uint64_t base=value%divisor,remainder=0;
	uint64_t result;
	if(quotient&&multiplier>UINT64_MAX/quotient)return UINT64_MAX;
	result=quotient*multiplier;
	quotient=0;
	for(int bit=31;bit>=0;bit--){
		uint64_t part=remainder*2U;
		uint64_t carry;
		if((multiplier>>bit)&1U)part+=base;
		carry=part/divisor;
		remainder=part%divisor;
		if(quotient>(UINT64_MAX-carry)/2U)return UINT64_MAX;
		quotient=quotient*2U+carry;
	}
	if(result>UINT64_MAX-quotient)return UINT64_MAX;
	return result+quotient;
#endif
}

int lpg_calculate_period(lpg_channel*channel,uint64_t requested){
	const uint32_t*clocks;
	const uint8_t*resolutions;
	unsigned num_clocks,num_resolutions;
	uint64_t maximum_period,minimum_period,best_error=UINT64_MAX;
	uint64_t best_period=0;
	unsigned best_clock=0,best_prediv=0,best_exp=0,best_resolution=0;
	uint64_t maximum_resolution;
	if(channel->subtype==LPG_SUBTYPE_HI_RES_PWM){
		clocks=lpg_clock_rates_hi,num_clocks=ARRAY_SIZE(lpg_clock_rates_hi);
		resolutions=lpg_resolutions_hi;
		num_resolutions=ARRAY_SIZE(lpg_resolutions_hi);
		maximum_resolution=(1ULL<<15)-1ULL;
	}else{
		clocks=lpg_clock_rates,num_clocks=ARRAY_SIZE(lpg_clock_rates);
		resolutions=lpg_resolutions;
		num_resolutions=ARRAY_SIZE(lpg_resolutions);
		maximum_resolution=(1ULL<<9)-1ULL;
	}
	minimum_period=(LPG_NSEC_PER_SEC*((1ULL<<resolutions[0])-1ULL))/
		clocks[num_clocks-1U];
	if(requested<=minimum_period)return EINVAL;
	maximum_period=LPG_NSEC_PER_SEC*maximum_resolution*LPG_MAX_PREDIV*
		(1ULL<<LPG_MAX_M)/1024ULL;
	if(requested>maximum_period)requested=maximum_period;
	for(unsigned resolution_index=0;resolution_index<num_resolutions;resolution_index++){
		if(!resolution_index&&(channel->subtype==LPG_SUBTYPE_LPG||channel->subtype==LPG_SUBTYPE_LPG_LITE))continue;
		uint64_t resolution=(1ULL<<resolutions[resolution_index])-1ULL;
		for(unsigned clock_index=1;clock_index<num_clocks;clock_index++){
			for(unsigned prediv_index=0;prediv_index<ARRAY_SIZE(lpg_predivs);prediv_index++){
				uint64_t denominator=LPG_NSEC_PER_SEC*
					lpg_predivs[prediv_index]*resolution;
				uint64_t ratio,actual,error;
				unsigned exponent;
				ratio=lpg_muldiv(requested,clocks[clock_index],denominator);
				if(ratio==UINT64_MAX||!ratio)continue;
				exponent=MIN(lpg_floor_log2(ratio),LPG_MAX_M);
				actual=(denominator*(1ULL<<exponent)+
					clocks[clock_index]-1U)/clocks[clock_index];
				if(actual>requested)continue;
				error=requested-actual;
				if(error>=best_error)continue;
				best_error=error,best_period=actual;
				best_clock=clock_index,best_prediv=prediv_index;
				best_exp=exponent,best_resolution=resolution_index;
			}
		}
	}
	if(!best_clock||!best_period)return ERANGE;
	channel->clock_select=(uint8_t)best_clock;
	channel->prediv_select=(uint8_t)best_prediv;
	channel->prediv_exp=(uint8_t)best_exp;
	channel->resolution_select=(uint8_t)best_resolution;
	channel->period_ns=best_period;
	return 0;
}

void lpg_calculate_duty(lpg_channel*channel,uint64_t duty_ns){
	const uint32_t*clocks;
	const uint8_t*resolutions;
	uint64_t denominator,value,maximum;
	if(channel->subtype==LPG_SUBTYPE_HI_RES_PWM){
		clocks=lpg_clock_rates_hi,resolutions=lpg_resolutions_hi;
	}else clocks=lpg_clock_rates,resolutions=lpg_resolutions;
	maximum=(1ULL<<resolutions[channel->resolution_select])-1ULL;
	denominator=LPG_NSEC_PER_SEC*lpg_predivs[channel->prediv_select]*
		(1ULL<<channel->prediv_exp);
	value=lpg_muldiv(duty_ns,clocks[channel->clock_select],denominator);
	channel->pwm_value=(uint16_t)MIN(value,maximum);
}

static int lpg_apply_frequency(lpg_channel*channel){
	qcom_lpg*lpg=channel->lpg;
	uint8_t value=channel->clock_select;
	int r;
	if(!channel->enabled)return 0;
	switch(channel->subtype){
		case LPG_SUBTYPE_LPG:value|=0x30U;break;
		case LPG_SUBTYPE_PWM:
			if(channel->resolution_select)value|=LPG_SIZE_SELECT;
			break;
		case LPG_SUBTYPE_HI_RES_PWM:
			value|=(uint8_t)(channel->resolution_select<<
				LPG_HI_RES_SIZE_SHIFT);
			break;
		case LPG_SUBTYPE_LPG_LITE:value|=BIT(4);break;
		default:return ENODEV;
	}
	if((r=lpg_write_byte(lpg,channel->base+LPG_SIZE_CLK_REG,value))!=0)
		return r;
	value=(uint8_t)(channel->prediv_select<<LPG_FREQ_PRE_DIV_SHIFT)|
		channel->prediv_exp;
	return lpg_write_byte(lpg,channel->base+LPG_PREDIV_CLK_REG,value);
}

static int lpg_apply_value(lpg_channel*channel){
	uint8_t value[2];
	if(!channel->enabled)return 0;
	value[0]=(uint8_t)channel->pwm_value;
	value[1]=(uint8_t)(channel->pwm_value>>8);
	return lpg_write(channel->lpg,channel->base+LPG_PWM_VALUE_REG,value,sizeof(value));
}

static int lpg_apply_control(lpg_channel*channel){
	uint8_t control=LPG_BUFFER_TRISTATE|LPG_SOURCE_PWM;
	int r;
	if(channel->enabled)control|=LPG_ENABLE_OUTPUT;
	if((r=lpg_write_byte(channel->lpg,channel->base+LPG_ENABLE_CONTROL_REG,control))!=0)return r;
	if(channel->enabled)return lpg_apply_value(channel);
	return 0;
}

int lpg_apply_channel(lpg_channel*channel){
	qcom_lpg*lpg=channel->lpg;
	int r,cleanup;
	if((r=lpg_update(lpg,channel->base+LPG_TYPE_CONFIG_REG,LPG_ENABLE_GLITCH_REMOVAL,LPG_ENABLE_GLITCH_REMOVAL))!=0)return r;
	if((r=lpg_apply_frequency(channel))==0)r=lpg_apply_value(channel);
	if(!r)r=lpg_apply_control(channel);
	if(!r)r=lpg_write_byte(lpg,channel->base+LPG_SYNC_REG,LPG_SYNC_PWM);
	cleanup=lpg_update(lpg,channel->base+LPG_TYPE_CONFIG_REG,LPG_ENABLE_GLITCH_REMOVAL,0);
	if(r)return r;
	return cleanup;
}

static int lpg_pwm_request(pwm_chip*chip,pwm_device*pwm){
	qcom_lpg*lpg=chip?chip->dev->data:NULL;
	if(!lpg||!pwm||pwm->hwpwm>=lpg->desc->num_channels)return EINVAL;
	if(lpg->channels[pwm->hwpwm].in_use)return EBUSY;
	return 0;
}

static int lpg_pwm_apply(pwm_chip*chip,pwm_device*pwm,const pwm_state*state){
	qcom_lpg*lpg=chip?chip->dev->data:NULL;
	lpg_channel*channel;
	int r;
	if(!lpg||!pwm||!state||pwm->hwpwm>=lpg->desc->num_channels)
		return EINVAL;
	if(state->polarity_inversed)return ENOTSUP;
	channel=&lpg->channels[pwm->hwpwm];
	do{
		r=mutex_lock(&lpg->lock);
	}while(r==EINTR);
	if(r)return r;
	if((r=lpg_pattern_clear(channel))!=0)goto out;
	if(state->enabled){
		r=lpg_calculate_period(channel,state->period_ns);
		if(!r)lpg_calculate_duty(channel,state->duty_cycle_ns);
		if(r)goto out;
	}
	channel->enabled=state->enabled;
	r=lpg_apply_channel(channel);
	out:
	mutex_unlock(&lpg->lock);
	return r;
}

static int lpg_pwm_get_state_locked(qcom_lpg*lpg,lpg_channel*channel,pwm_state*state){
	const uint32_t*clocks;
	const uint8_t*resolutions;
	uint8_t size_clock,prediv,value[2],control;
	unsigned clock_index,resolution_index,prediv_index,exponent;
	uint64_t resolution,clock;
	int r;
	if((r=lpg_read(lpg,channel->base+LPG_SIZE_CLK_REG,&size_clock,1))!=0)
		return r;
	if(channel->subtype==LPG_SUBTYPE_HI_RES_PWM){
		clocks=lpg_clock_rates_hi,resolutions=lpg_resolutions_hi;
		clock_index=size_clock&LPG_HI_RES_CLK_SELECT_MASK;
		resolution_index=(size_clock&LPG_HI_RES_SIZE_MASK)>>
			LPG_HI_RES_SIZE_SHIFT;
		if(clock_index>=ARRAY_SIZE(lpg_clock_rates_hi)||resolution_index>=ARRAY_SIZE(lpg_resolutions_hi))return EIO;
	}else{
		clocks=lpg_clock_rates,resolutions=lpg_resolutions;
		clock_index=size_clock&LPG_CLK_SELECT_MASK;
		resolution_index=!!(size_clock&LPG_SIZE_SELECT);
	}
	clock=clocks[clock_index];
	*state=(pwm_state){.polarity_inversed=false};
	if(clock){
		if((r=lpg_read(lpg,channel->base+LPG_PREDIV_CLK_REG,&prediv,1))!=0)return r;
		prediv_index=(prediv&LPG_FREQ_PRE_DIV_MASK)>>
			LPG_FREQ_PRE_DIV_SHIFT;
		exponent=prediv&LPG_FREQ_EXP_MASK;
		if(prediv_index>=ARRAY_SIZE(lpg_predivs))return EIO;
		if((r=lpg_read(lpg,channel->base+LPG_PWM_VALUE_REG,value,sizeof(value)))!=0)return r;
		resolution=(1ULL<<resolutions[resolution_index])-1ULL;
		state->period_ns=(LPG_NSEC_PER_SEC*resolution*
			lpg_predivs[prediv_index]*(1ULL<<exponent)+clock-1U)/clock;
		state->duty_cycle_ns=(LPG_NSEC_PER_SEC*
			((uint16_t)value[0]|(uint16_t)value[1]<<8)*
			lpg_predivs[prediv_index]*(1ULL<<exponent)+clock-1U)/clock;
		if(state->duty_cycle_ns>state->period_ns)
			state->duty_cycle_ns=state->period_ns;
	}
	if((r=lpg_read(lpg,channel->base+LPG_ENABLE_CONTROL_REG,&control,1))!=0)
		return r;
	state->enabled=!!(control&LPG_ENABLE_OUTPUT);
	return 0;
}

static int lpg_pwm_get_state(pwm_chip*chip,pwm_device*pwm,pwm_state*state){
	qcom_lpg*lpg=chip?chip->dev->data:NULL;
	int r;
	if(!lpg||!pwm||!state||pwm->hwpwm>=lpg->desc->num_channels)
		return EINVAL;
	do{
		r=mutex_lock(&lpg->lock);
	}while(r==EINTR);
	if(r)return r;
	r=lpg_pwm_get_state_locked(lpg,&lpg->channels[pwm->hwpwm],state);
	mutex_unlock(&lpg->lock);
	return r;
}

const pwm_ops lpg_pwm_ops={
	.request=lpg_pwm_request,
	.apply=lpg_pwm_apply,
	.get_state=lpg_pwm_get_state,
	.apply_pattern=lpg_pwm_pattern,
};

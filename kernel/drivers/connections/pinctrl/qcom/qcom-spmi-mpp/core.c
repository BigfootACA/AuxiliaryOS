// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm SPMI PMIC MPP/pinctrl, based on Linux pinctrl-spmi-mpp.c. */

#include"qcom-spmi-mpp.h"

const char*const pmic_mpp_groups[PMIC_MPP_MAX_PINS]={
	"mpp1","mpp2","mpp3","mpp4","mpp5","mpp6","mpp7","mpp8",
};

const char*const pmic_mpp_functions[PMIC_MPP_FUNC_SINK+1]={
	[PMIC_MPP_FUNC_DIGITAL]="digital",
	[PMIC_MPP_FUNC_ANALOG]="analog",
	[PMIC_MPP_FUNC_SINK]="sink",
};

int pmic_mpp_read(pmic_mpp_state*state,const pmic_mpp_pad*pad,uint16_t offset,uint8_t*value){
	uint32_t address;
	if(unlikely(!state||!pad||!value||(address=(uint32_t)pad->base+offset)>UINT16_MAX))return EINVAL;
	return spmi_read(&state->spmi,(uint16_t)address,value,1);
}

static int pmic_mpp_write(pmic_mpp_state*state,const pmic_mpp_pad*pad,
	uint16_t offset,uint8_t value){
	uint32_t address;
	if(unlikely(!state||!pad||(address=(uint32_t)pad->base+offset)>UINT16_MAX))return EINVAL;
	return spmi_write(&state->spmi,(uint16_t)address,&value,1);
}

static uint8_t pmic_mpp_mode(const pmic_mpp_pad*pad){
	switch(pad->function){
		case PMIC_MPP_FUNC_ANALOG:
			if(pad->input_enabled&&pad->output_enabled)return PMIC_MPP_MODE_ANALOG_BIDIR;
			if(pad->input_enabled)return PMIC_MPP_MODE_ANALOG_INPUT;
			return PMIC_MPP_MODE_ANALOG_OUTPUT;
		case PMIC_MPP_FUNC_DIGITAL:
			if(pad->input_enabled&&pad->output_enabled)return PMIC_MPP_MODE_DIGITAL_BIDIR;
			if(pad->input_enabled)return PMIC_MPP_MODE_DIGITAL_INPUT;
			return PMIC_MPP_MODE_DIGITAL_OUTPUT;
		case PMIC_MPP_FUNC_SINK:
		default:return PMIC_MPP_MODE_CURRENT_SINK;
	}
}

static uint8_t pmic_mpp_selector(const pmic_mpp_pad*pad){
	if(pad->dtest)return (uint8_t)(PMIC_MPP_SELECTOR_DTEST_FIRST+pad->dtest-1U);
	if(pad->paired)return PMIC_MPP_SELECTOR_PAIRED;
	return PMIC_MPP_SELECTOR_NORMAL;
}

int pmic_mpp_commit(pmic_mpp_state*state,const pmic_mpp_pad*next){
	uint8_t value;
	int r;
	if(unlikely(!state||!next||next->function>PMIC_MPP_FUNC_SINK))return EINVAL;
	value=(uint8_t)(next->power_source&PMIC_MPP_VIN_MASK);
	if((r=pmic_mpp_write(state,next,PMIC_MPP_REG_DIG_VIN_CTL,value))!=0)return r;
	if(next->has_pullup){
		value=(uint8_t)(next->pullup&PMIC_MPP_PULL_MASK);
		if((r=pmic_mpp_write(state,next,PMIC_MPP_REG_DIG_PULL_CTL,value))!=0)return r;
	}
	if((r=pmic_mpp_write(state,next,PMIC_MPP_REG_AIN_CTL,
		(uint8_t)(next->amux_input&PMIC_MPP_AIN_ROUTE_MASK)))!=0)return r;
	if((r=pmic_mpp_write(state,next,PMIC_MPP_REG_AOUT_CTL,next->aout_level))!=0)return r;
	value=(uint8_t)((pmic_mpp_mode(next)<<PMIC_MPP_MODE_DIR_SHIFT)|
		(pmic_mpp_selector(next)<<PMIC_MPP_MODE_FUNCTION_SHIFT)|
		(next->out_value?PMIC_MPP_MODE_VALUE:0U));
	if((r=pmic_mpp_write(state,next,PMIC_MPP_REG_MODE_CTL,value))!=0)return r;
	if((r=pmic_mpp_write(state,next,PMIC_MPP_REG_SINK_CTL,next->drive_strength))!=0)return r;
	return pmic_mpp_write(state,next,PMIC_MPP_REG_EN_CTL,
		next->enabled?(uint8_t)BIT(PMIC_MPP_MASTER_EN_SHIFT):0U);
}

int pmic_mpp_populate(pmic_mpp_state*state,pmic_mpp_pad*pad){
	uint8_t type,subtype,value,mode,selector;
	int r;
	if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_TYPE,&type))!=0)return r;
	if(type!=PMIC_MPP_TYPE)return ENODEV;
	if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_SUBTYPE,&subtype))!=0)return r;
	switch(subtype){
		case PMIC_MPP_SUBTYPE_4CH_NO_ANA_OUT:
		case PMIC_MPP_SUBTYPE_ULT_4CH_NO_ANA_OUT:
		case PMIC_MPP_SUBTYPE_4CH_NO_SINK:
		case PMIC_MPP_SUBTYPE_ULT_4CH_NO_SINK:
		case PMIC_MPP_SUBTYPE_4CH_FULL_FUNC:pad->num_sources=4;break;
		case PMIC_MPP_SUBTYPE_8CH_FULL_FUNC:pad->num_sources=8;break;
		default:return ENODEV;
	}
	if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_MODE_CTL,&value))!=0)return r;
	pad->out_value=!!(value&PMIC_MPP_MODE_VALUE);
	mode=(value>>PMIC_MPP_MODE_DIR_SHIFT)&PMIC_MPP_MODE_DIR_MASK;
	switch(mode){
		case PMIC_MPP_MODE_DIGITAL_INPUT:
			pad->input_enabled=true,pad->function=PMIC_MPP_FUNC_DIGITAL;break;
		case PMIC_MPP_MODE_DIGITAL_OUTPUT:
			pad->output_enabled=true,pad->function=PMIC_MPP_FUNC_DIGITAL;break;
		case PMIC_MPP_MODE_DIGITAL_BIDIR:
			pad->input_enabled=pad->output_enabled=true,pad->function=PMIC_MPP_FUNC_DIGITAL;break;
		case PMIC_MPP_MODE_ANALOG_BIDIR:
			pad->input_enabled=pad->output_enabled=true,pad->function=PMIC_MPP_FUNC_ANALOG;break;
		case PMIC_MPP_MODE_ANALOG_INPUT:
			pad->input_enabled=true,pad->function=PMIC_MPP_FUNC_ANALOG;break;
		case PMIC_MPP_MODE_ANALOG_OUTPUT:
			pad->output_enabled=true,pad->function=PMIC_MPP_FUNC_ANALOG;break;
		case PMIC_MPP_MODE_CURRENT_SINK:
			pad->output_enabled=true,pad->function=PMIC_MPP_FUNC_SINK;break;
		default:return ENODEV;
	}
	selector=(value>>PMIC_MPP_MODE_FUNCTION_SHIFT)&PMIC_MPP_MODE_FUNCTION_MASK;
	if(selector>=PMIC_MPP_SELECTOR_DTEST_FIRST)
		pad->dtest=(uint8_t)(selector-PMIC_MPP_SELECTOR_DTEST_FIRST+1U);
	else if(selector==PMIC_MPP_SELECTOR_PAIRED)pad->paired=true;
	if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_DIG_VIN_CTL,&value))!=0)return r;
	pad->power_source=value&PMIC_MPP_VIN_MASK;
	if(subtype!=PMIC_MPP_SUBTYPE_ULT_4CH_NO_ANA_OUT&&
		subtype!=PMIC_MPP_SUBTYPE_ULT_4CH_NO_SINK){
		if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_DIG_PULL_CTL,&value))!=0)return r;
		pad->pullup=value&PMIC_MPP_PULL_MASK,pad->has_pullup=true;
	}
	if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_AIN_CTL,&value))!=0)return r;
	pad->amux_input=value&PMIC_MPP_AIN_ROUTE_MASK;
	if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_SINK_CTL,&value))!=0)return r;
	pad->drive_strength=value;
	if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_AOUT_CTL,&value))!=0)return r;
	pad->aout_level=value;
	if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_EN_CTL,&value))!=0)return r;
	pad->enabled=!!value;
	return 0;
}

int pmic_mpp_configure(pmic_mpp_state*state,unsigned pin,
	enum pin_config_param param,uint32_t argument){
	pmic_mpp_pad next;
	uintn_t flags;
	int r=0;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	flags=spinlock_lock_irqsave(&state->lock);
	next=state->pads[pin],next.enabled=true;
	switch(param){
		case PIN_CONFIG_BIAS_DISABLE:next.pullup=PMIC_MPP_PULL_UP_OPEN;break;
		case PIN_CONFIG_BIAS_PULL_UP:
			switch(argument){
				case 1:case 30000:next.pullup=PMIC_MPP_PULL_UP_30KOHM;break;
				case 600:next.pullup=PMIC_MPP_PULL_UP_0P6KOHM;break;
				case 10000:next.pullup=PMIC_MPP_PULL_UP_10KOHM;break;
				default:r=EINVAL;break;
			}
			break;
		case PIN_CONFIG_BIAS_HIGH_IMPEDANCE:next.enabled=false;break;
		case PIN_CONFIG_INPUT_ENABLE:next.input_enabled=true;break;
		case PIN_CONFIG_INPUT_DISABLE:next.input_enabled=false;break;
		case PIN_CONFIG_OUTPUT_ENABLE:
		case PIN_CONFIG_OUTPUT:
			next.output_enabled=true;
			if(param==PIN_CONFIG_OUTPUT)next.out_value=!!argument;
			break;
		case PIN_CONFIG_OUTPUT_DISABLE:next.output_enabled=false;break;
		case PIN_CONFIG_POWER_SOURCE:
			if(argument>=next.num_sources)r=EINVAL;
			else next.power_source=(uint8_t)argument;
			break;
		case PIN_CONFIG_DRIVE_STRENGTH:
			if(argument>UINT8_MAX)r=EINVAL;
			else next.drive_strength=(uint8_t)argument;
			break;
		default:r=ENOTSUP;break;
	}
	if(!r&&(r=pmic_mpp_commit(state,&next))==0)state->pads[pin]=next;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

int pmic_mpp_set_mux(pmic_mpp_state*state,unsigned pin,unsigned function){
	pmic_mpp_pad next;
	uintn_t flags;
	int r;
	if(unlikely(!state||pin>=state->npins||function>PMIC_MPP_FUNC_SINK))return EINVAL;
	flags=spinlock_lock_irqsave(&state->lock);
	next=state->pads[pin],next.function=(uint8_t)function;
	if((r=pmic_mpp_commit(state,&next))==0)state->pads[pin]=next;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

int pmic_mpp_set_direction(pmic_mpp_state*state,unsigned pin,bool input,bool value){
	pmic_mpp_pad next;
	uintn_t flags;
	int r;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	flags=spinlock_lock_irqsave(&state->lock);
	next=state->pads[pin],next.enabled=true;
	next.input_enabled=input,next.output_enabled=!input;
	if(!input)next.out_value=value;
	if((r=pmic_mpp_commit(state,&next))==0)state->pads[pin]=next;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

int pmic_mpp_get_groups_count(pinctrl_dev*pctldev){
	pmic_mpp_state*state=pinctrl_get_drvdata(pctldev);
	return state?(int)state->npins:EINVAL;
}

const char*pmic_mpp_get_group_name(pinctrl_dev*pctldev,unsigned group){
	pmic_mpp_state*state=pinctrl_get_drvdata(pctldev);
	return state&&group<state->npins?pmic_mpp_groups[group]:NULL;
}

int pmic_mpp_get_group_pins(pinctrl_dev*pctldev,unsigned group,
	const unsigned**pins,unsigned*num_pins){
	pmic_mpp_state*state=pinctrl_get_drvdata(pctldev);
	if(unlikely(!state||!pins||!num_pins||group>=state->npins))return EINVAL;
	*pins=&state->pins[group].number,*num_pins=1;
	return 0;
}

int pmic_mpp_get_functions_count(pinctrl_dev*pctldev){
	(void)pctldev;
	return ARRAY_SIZE(pmic_mpp_functions);
}

const char*pmic_mpp_get_function_name(pinctrl_dev*pctldev,unsigned function){
	(void)pctldev;
	return function<ARRAY_SIZE(pmic_mpp_functions)?pmic_mpp_functions[function]:NULL;
}

int pmic_mpp_get_function_groups(pinctrl_dev*pctldev,unsigned function,
	const char*const**groups,unsigned*num_groups){
	pmic_mpp_state*state=pinctrl_get_drvdata(pctldev);
	if(unlikely(!state||!groups||!num_groups||function>=ARRAY_SIZE(pmic_mpp_functions)))return EINVAL;
	*groups=pmic_mpp_groups,*num_groups=state->npins;
	return 0;
}

int pmic_mpp_pin_config_set(pinctrl_dev*pctldev,unsigned pin,
	enum pin_config_param param,uint32_t argument){
	return pmic_mpp_configure(pinctrl_get_drvdata(pctldev),pin,param,argument);
}

int pmic_mpp_group_config_set(pinctrl_dev*pctldev,unsigned group,
	enum pin_config_param param,uint32_t argument){
	return pmic_mpp_pin_config_set(pctldev,group,param,argument);
}

int pmic_mpp_parent_hwirq(unsigned pin,uint32_t*parent){
	if(unlikely(!parent||pin>=PMIC_MPP_MAX_PINS))return EINVAL;
	*parent=PMIC_MPP_IRQ_PID_BASE+pin;
	return 0;
}

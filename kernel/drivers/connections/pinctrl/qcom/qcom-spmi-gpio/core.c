/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SPMI PMIC GPIO/pinctrl, based on Linux pinctrl-spmi-gpio.c. */

#include"qcom-spmi-gpio.h"

const char*const pmic_gpio_groups[PMIC_GPIO_MAX_PINS]={
	"gpio1","gpio2","gpio3","gpio4","gpio5","gpio6","gpio7","gpio8",
	"gpio9","gpio10","gpio11","gpio12","gpio13","gpio14","gpio15",
	"gpio16","gpio17","gpio18","gpio19","gpio20","gpio21","gpio22",
	"gpio23","gpio24","gpio25","gpio26","gpio27","gpio28","gpio29",
	"gpio30","gpio31","gpio32","gpio33","gpio34","gpio35","gpio36",
};

const char*const pmic_gpio_functions[PMIC_GPIO_FUNC_DTEST4+1]={
	[PMIC_GPIO_FUNC_NORMAL]="normal",
	[PMIC_GPIO_FUNC_PAIRED]="paired",
	[PMIC_GPIO_FUNC_FUNC1]="func1",
	[PMIC_GPIO_FUNC_FUNC2]="func2",
	[PMIC_GPIO_FUNC_FUNC3]="func3",
	[PMIC_GPIO_FUNC_FUNC4]="func4",
	[PMIC_GPIO_FUNC_DTEST1]="dtest1",
	[PMIC_GPIO_FUNC_DTEST2]="dtest2",
	[PMIC_GPIO_FUNC_DTEST3]="dtest3",
	[PMIC_GPIO_FUNC_DTEST4]="dtest4",
};

int pmic_gpio_read(pmic_gpio_state*state,const pmic_gpio_pad*pad,uint16_t offset,uint8_t*value){
	uint32_t address;
	if(unlikely(!state||!pad||!value||(address=(uint32_t)pad->base+offset)>UINT16_MAX))return EINVAL;
	return spmi_read(&state->spmi,(uint16_t)address,value,1);
}

static int pmic_gpio_write(pmic_gpio_state*state,const pmic_gpio_pad*pad,uint16_t offset,uint8_t value){
	uint32_t address;
	if(unlikely(!state||!pad||(address=(uint32_t)pad->base+offset)>UINT16_MAX))return EINVAL;
	return spmi_write(&state->spmi,(uint16_t)address,&value,1);
}

static uint8_t pmic_gpio_direction_value(const pmic_gpio_pad*pad){
	if(pad->analog_pass)return PMIC_GPIO_MODE_ANALOG_PASS_THRU;
	if(pad->input_enabled&&pad->output_enabled)
		return PMIC_GPIO_MODE_DIGITAL_INPUT_OUTPUT;
	if(pad->output_enabled)return PMIC_GPIO_MODE_DIGITAL_OUTPUT;
	return PMIC_GPIO_MODE_DIGITAL_INPUT;
}

int pmic_gpio_commit(pmic_gpio_state*state,const pmic_gpio_pad*next){
	uint8_t value,dir=pmic_gpio_direction_value(next);
	int r;
	if((r=pmic_gpio_write(state,next,PMIC_GPIO_REG_DIG_VIN_CTL,next->power_source&PMIC_GPIO_VIN_MASK))!=0)return r;
	if((r=pmic_gpio_write(state,next,PMIC_GPIO_REG_DIG_PULL_CTL,next->pull&PMIC_GPIO_PULL_MASK))!=0)return r;
	value=(uint8_t)(((next->buffer_type&PMIC_GPIO_OUT_TYPE_MASK)<<PMIC_GPIO_OUT_TYPE_SHIFT)|(next->strength&PMIC_GPIO_OUT_STRENGTH_MASK));
	if((r=pmic_gpio_write(state,next,PMIC_GPIO_REG_DIG_OUT_CTL,value))!=0)return r;
	if(!next->dtest_buffer)value=0;
	else if(next->lv_mv_type)value=(uint8_t)(PMIC_GPIO_LV_MV_DIG_IN_DTEST_EN|
		((next->dtest_buffer-1U)&PMIC_GPIO_LV_MV_DIG_IN_DTEST_MASK));
	else value=(uint8_t)BIT(next->dtest_buffer-1U);
	if((r=pmic_gpio_write(state,next,PMIC_GPIO_REG_DIG_IN_CTL,value))!=0)return r;
	if(next->lv_mv_type){
		if((r=pmic_gpio_write(state,next,PMIC_GPIO_REG_MODE_CTL,dir&PMIC_GPIO_LV_MV_MODE_DIR_MASK))!=0)return r;
		if(unlikely(!next->atest||next->atest>4U))return EINVAL;
		if((r=pmic_gpio_write(state,next,PMIC_GPIO_REG_LV_MV_ANA_PASS_THRU_SEL,(uint8_t)(next->atest-1U)))!=0)return r;
		value=(uint8_t)((next->out_value?PMIC_GPIO_LV_MV_OUTPUT_INVERT:0U)|
			(next->function&PMIC_GPIO_LV_MV_OUTPUT_SOURCE_MASK));
		if((r=pmic_gpio_write(state,next,PMIC_GPIO_REG_LV_MV_DIG_OUT_SOURCE_CTL,value))!=0)return r;
	}else{
		value=(uint8_t)((dir<<PMIC_GPIO_MODE_DIR_SHIFT)|
			((next->function&PMIC_GPIO_MODE_FUNCTION_MASK)<<PMIC_GPIO_MODE_FUNCTION_SHIFT)|
			(next->out_value?PMIC_GPIO_MODE_VALUE:0U));
		if((r=pmic_gpio_write(state,next,PMIC_GPIO_REG_MODE_CTL,value))!=0)return r;
	}
	return pmic_gpio_write(state,next,PMIC_GPIO_REG_EN_CTL,next->enabled?PMIC_GPIO_MASTER_EN:0U);
}

int pmic_gpio_populate(pmic_gpio_state*state,pmic_gpio_pad*pad){
	uint8_t type,subtype,value,dir;
	int r;
	if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_TYPE,&type))!=0)return r;
	if(type!=PMIC_GPIO_TYPE)return ENODEV;
	if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_SUBTYPE,&subtype))!=0)return r;
	switch(subtype){
		case PMIC_GPIO_SUBTYPE_GPIO_4CH:
			pad->have_buffer=true;
			/* fallthrough */
		case PMIC_GPIO_SUBTYPE_GPIOC_4CH:pad->num_sources=4;break;
		case PMIC_GPIO_SUBTYPE_GPIO_8CH:
			pad->have_buffer=true;
			/* fallthrough */
		case PMIC_GPIO_SUBTYPE_GPIOC_8CH:pad->num_sources=8;break;
		case PMIC_GPIO_SUBTYPE_GPIO_LV:
			pad->num_sources=1,pad->have_buffer=true,pad->lv_mv_type=true;break;
		case PMIC_GPIO_SUBTYPE_GPIO_MV:
			pad->num_sources=2,pad->have_buffer=true,pad->lv_mv_type=true;break;
		case PMIC_GPIO_SUBTYPE_GPIO_LV_VIN2:
		case PMIC_GPIO_SUBTYPE_GPIO_LV_VIN2_CLK:
			pad->num_sources=2,pad->have_buffer=true,pad->lv_mv_type=true;break;
		case PMIC_GPIO_SUBTYPE_GPIO_MV_VIN3:
		case PMIC_GPIO_SUBTYPE_GPIO_MV_VIN3_CLK:
			pad->num_sources=3,pad->have_buffer=true,pad->lv_mv_type=true;break;
		default:return ENODEV;
	}
	if(pad->lv_mv_type){
		if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_LV_MV_DIG_OUT_SOURCE_CTL,&value))!=0)return r;
		pad->out_value=!!(value&PMIC_GPIO_LV_MV_OUTPUT_INVERT);
		pad->function=value&PMIC_GPIO_LV_MV_OUTPUT_SOURCE_MASK;
		if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_MODE_CTL,&value))!=0)return r;
		dir=value&PMIC_GPIO_LV_MV_MODE_DIR_MASK;
	}else{
		if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_MODE_CTL,&value))!=0)return r;
		pad->out_value=!!(value&PMIC_GPIO_MODE_VALUE);
		pad->function=(value>>PMIC_GPIO_MODE_FUNCTION_SHIFT)&
			PMIC_GPIO_MODE_FUNCTION_MASK;
		dir=(value>>PMIC_GPIO_MODE_DIR_SHIFT)&PMIC_GPIO_MODE_DIR_MASK;
	}
	switch(dir){
		case PMIC_GPIO_MODE_DIGITAL_INPUT:
			pad->input_enabled=true;break;
		case PMIC_GPIO_MODE_DIGITAL_OUTPUT:
			pad->output_enabled=true;break;
		case PMIC_GPIO_MODE_DIGITAL_INPUT_OUTPUT:
			pad->input_enabled=true,pad->output_enabled=true;break;
		case PMIC_GPIO_MODE_ANALOG_PASS_THRU:
			if(!pad->lv_mv_type)return ENODEV;
			pad->analog_pass=true;break;
		default:return ENODEV;
	}
	if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_DIG_VIN_CTL,&value))!=0)return r;
	pad->power_source=value&PMIC_GPIO_VIN_MASK;
	if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_DIG_PULL_CTL,&value))!=0)return r;
	pad->pull=value&PMIC_GPIO_PULL_MASK;
	if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_DIG_IN_CTL,&value))!=0)return r;
	if(pad->lv_mv_type&&(value&PMIC_GPIO_LV_MV_DIG_IN_DTEST_EN))
		pad->dtest_buffer=(value&PMIC_GPIO_LV_MV_DIG_IN_DTEST_MASK)+1U;
	else if(!pad->lv_mv_type)
		pad->dtest_buffer=(uint8_t)__builtin_ffs(value&PMIC_GPIO_DIG_IN_DTEST_MASK);
	if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_DIG_OUT_CTL,&value))!=0)return r;
	pad->strength=value&PMIC_GPIO_OUT_STRENGTH_MASK;
	pad->buffer_type=(value>>PMIC_GPIO_OUT_TYPE_SHIFT)&PMIC_GPIO_OUT_TYPE_MASK;
	if(pad->lv_mv_type){
		if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_LV_MV_ANA_PASS_THRU_SEL,&value))!=0)return r;
		pad->atest=(value&PMIC_GPIO_ANA_MUX_MASK)+1U;
	}else pad->atest=1;
	if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_EN_CTL,&value))!=0)return r;
	pad->enabled=!!(value&PMIC_GPIO_MASTER_EN);
	return 0;
}

int pmic_gpio_function_encode(const pmic_gpio_pad*pad,unsigned selector,uint8_t*encoded){
	if(unlikely(!pad||!encoded||selector>=ARRAY_SIZE(pmic_gpio_functions)))return EINVAL;
	if(pad->lv_mv_type){
		*encoded=(uint8_t)selector;
		return 0;
	}
	if(selector==PMIC_GPIO_FUNC_FUNC3||selector==PMIC_GPIO_FUNC_FUNC4)return ENOTSUP;
	*encoded=(uint8_t)(selector>=PMIC_GPIO_FUNC_DTEST1?selector-2U:selector);
	return 0;
}

int pmic_gpio_update_function(pmic_gpio_state*state,unsigned pin,unsigned selector){
	pmic_gpio_pad next;
	uintn_t flags;
	int r;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	if(state->reserved&BIT(pin))return EBUSY;
	flags=spinlock_lock_irqsave(&state->lock);
	next=state->pads[pin];
	if((r=pmic_gpio_function_encode(&next,selector,&next.function))==0&&(r=pmic_gpio_commit(state,&next))==0)state->pads[pin]=next;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

int pmic_gpio_configure(pmic_gpio_state*state,unsigned pin,enum pin_config_param param,uint32_t argument){
	pmic_gpio_pad next;
	uintn_t flags;
	int r=0;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	if(state->reserved&BIT(pin))return EBUSY;
	flags=spinlock_lock_irqsave(&state->lock);
	next=state->pads[pin],next.enabled=true;
	switch(param){
		case PIN_CONFIG_BIAS_DISABLE:next.pull=PMIC_GPIO_PULL_DISABLE;break;
		case PIN_CONFIG_BIAS_PULL_UP:next.pull=PMIC_GPIO_PULL_UP_30;break;
		case PIN_CONFIG_BIAS_PULL_DOWN:
			next.pull=argument?PMIC_GPIO_PULL_DOWN:PMIC_GPIO_PULL_DISABLE;break;
		case PIN_CONFIG_BIAS_HIGH_IMPEDANCE:next.enabled=false;break;
		case PIN_CONFIG_DRIVE_PUSH_PULL:next.buffer_type=PMIC_GPIO_OUT_BUF_CMOS;break;
		case PIN_CONFIG_DRIVE_OPEN_DRAIN:
			if(!next.have_buffer){
				r=ENOTSUP;
				break;
			}
			next.buffer_type=PMIC_GPIO_OUT_BUF_OPEN_DRAIN_NMOS;break;
		case PIN_CONFIG_DRIVE_OPEN_SOURCE:
			if(!next.have_buffer){
				r=ENOTSUP;
				break;
			}
			next.buffer_type=PMIC_GPIO_OUT_BUF_OPEN_DRAIN_PMOS;break;
		case PIN_CONFIG_INPUT_ENABLE:next.input_enabled=true;break;
		case PIN_CONFIG_INPUT_DISABLE:next.input_enabled=false;break;
		case PIN_CONFIG_OUTPUT_ENABLE:next.output_enabled=true;break;
		case PIN_CONFIG_OUTPUT_DISABLE:next.output_enabled=false;break;
		case PIN_CONFIG_OUTPUT:
			next.output_enabled=true,next.out_value=!!argument;break;
		case PIN_CONFIG_POWER_SOURCE:
			if(argument>=next.num_sources){
				r=EINVAL;
				break;
			}
			next.power_source=(uint8_t)argument;break;
		case PIN_CONFIG_DRIVE_STRENGTH:r=ENOTSUP;break;
		default:r=EINVAL;break;
	}
	if(!r&&(r=pmic_gpio_commit(state,&next))==0)state->pads[pin]=next;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

int pmic_gpio_get_groups_count(pinctrl_dev*pctldev){
	pmic_gpio_state*state=pinctrl_get_drvdata(pctldev);
	return state?(int)state->npins:EINVAL;
}

const char*pmic_gpio_get_group_name(pinctrl_dev*pctldev,unsigned group){
	pmic_gpio_state*state=pinctrl_get_drvdata(pctldev);
	return state&&group<state->npins?pmic_gpio_groups[group]:NULL;
}

int pmic_gpio_get_group_pins(pinctrl_dev*pctldev,unsigned group,const unsigned**pins,unsigned*num_pins){
	pmic_gpio_state*state=pinctrl_get_drvdata(pctldev);
	if(unlikely(!state||!pins||!num_pins||group>=state->npins))return EINVAL;
	*pins=&state->pins[group].number,*num_pins=1;
	return 0;
}

int pmic_gpio_get_functions_count(pinctrl_dev*pctldev){
	(void)pctldev;
	return ARRAY_SIZE(pmic_gpio_functions);
}

const char*pmic_gpio_get_function_name(pinctrl_dev*pctldev,unsigned function){
	(void)pctldev;
	return function<ARRAY_SIZE(pmic_gpio_functions)?pmic_gpio_functions[function]:NULL;
}

int pmic_gpio_get_function_groups(pinctrl_dev*pctldev,unsigned function,const char*const**groups,unsigned*num_groups){
	pmic_gpio_state*state=pinctrl_get_drvdata(pctldev);
	if(unlikely(!state||!groups||!num_groups||function>=ARRAY_SIZE(pmic_gpio_functions)))return EINVAL;
	*groups=pmic_gpio_groups,*num_groups=state->npins;
	return 0;
}

int pmic_gpio_set_mux(pinctrl_dev*pctldev,unsigned function,unsigned group){
	return pmic_gpio_update_function(pinctrl_get_drvdata(pctldev),group,function);
}

int pmic_gpio_pin_config_set(pinctrl_dev*pctldev,unsigned pin,enum pin_config_param param,uint32_t argument){
	return pmic_gpio_configure(pinctrl_get_drvdata(pctldev),pin,param,argument);
}

int pmic_gpio_group_config_set(pinctrl_dev*pctldev,unsigned group,enum pin_config_param param,uint32_t argument){
	return pmic_gpio_pin_config_set(pctldev,group,param,argument);
}

bool pmic_gpio_has_property(of_node*node,const char*name){
	return of_count_u8(node,name)>=0;
}

int pmic_gpio_optional_u32(of_node*node,const char*name,bool*present,uint32_t*value){
	if(!pmic_gpio_has_property(node,name)){
		*present=false;
		return 0;
	}
	*present=true;
	return of_read_u32(node,name,value)==0?0:EINVAL;
}

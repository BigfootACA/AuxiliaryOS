#define TAG "rk8xx-pinctrl-clock-regulator"
#include "rk8xx-private.h"

static int rk8xx_pinctrl_group_count(pinctrl_dev*pctldev){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	return data&&data->pin_variant?(int)data->pin_variant->npins:EINVAL;
}

static const char*rk8xx_pinctrl_group_name(pinctrl_dev*pctldev,unsigned group){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	return data&&data->pin_variant&&group<data->pin_variant->npins?
		data->pin_variant->pins[group]:NULL;
}

static int rk8xx_pinctrl_group_pins(pinctrl_dev*pctldev,unsigned group,const unsigned**pins,unsigned*num_pins){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	if(
		!data||!data->pin_variant||group>=data->pin_variant->npins||
		!pins||!num_pins
	)return EINVAL;
	*pins=&data->pin_numbers[group];
	*num_pins=1;
	return 0;
}

static int rk8xx_pinctrl_function_count(pinctrl_dev*pctldev){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	return data&&data->pin_variant?(int)data->pin_variant->nfunctions:EINVAL;
}

static const char*rk8xx_pinctrl_function_name(pinctrl_dev*pctldev,unsigned function){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	return data&&data->pin_variant&&function<data->pin_variant->nfunctions?
		data->pin_variant->functions[function]:NULL;
}

static int rk8xx_pinctrl_function_groups(pinctrl_dev*pctldev,unsigned function,const char*const**groups,unsigned*num_groups){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	if(
		!data||!data->pin_variant||function>=data->pin_variant->nfunctions||
		!groups||!num_groups
	)return EINVAL;
	*groups=data->pin_variant->pins;
	*num_groups=data->pin_variant->npins;
	return 0;
}

static int rk8xx_pinctrl_set_mux(pinctrl_dev*pctldev,unsigned function,unsigned group){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	return rk8xx_pin_set_mux(data,group,function);
}

static int rk8xx_pinctrl_gpio_request(pinctrl_dev*pctldev,unsigned pin){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	if(data&&data->pin_variant)
		return rk8xx_pin_set_mux(data,pin,data->pin_variant->gpio_mux);
	return EINVAL;
}

static int rk8xx_pinctrl_gpio_direction(pinctrl_dev*pctldev,unsigned pin,bool input){
	return rk8xx_pin_set_direction(pinctrl_get_drvdata(pctldev),pin,input);
}

static int rk8xx_pinctrl_pin_config(pinctrl_dev*pctldev,unsigned pin,enum pin_config_param param,uint32_t argument){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	int r;
	if(!data||!data->pin_variant||pin>=data->pin_variant->npins)return EINVAL;
	switch(param){
		case PIN_CONFIG_OUTPUT:
			if((r=rk8xx_gpio_set(&data->gpio,pin,!!argument))!=0)return r;
			return rk8xx_pin_set_direction(data,pin,false);
		case PIN_CONFIG_OUTPUT_ENABLE:
			if(argument)
				return rk8xx_pin_set_direction(data,pin,false);
			return ENOTSUP;
		case PIN_CONFIG_INPUT_ENABLE:
			if(argument)
				return rk8xx_pin_set_direction(data,pin,true);
			return ENOTSUP;
		default:return ENOTSUP;
	}
}

static int rk8xx_find_name(const char*const*names,unsigned count,const char*name,unsigned*out){
	if(!names||!name||!out)return EINVAL;
	for(unsigned i=0;i<count;i++)if(strcmp(names[i],name)==0){
		*out=i;
		return 0;
	}
	return ENOENT;
}

static int rk8xx_pinctrl_dt_apply(pinctrl_dev*pctldev,of_node*node){
	rk8xx_data*data=pinctrl_get_drvdata(pctldev);
	char*function_name=NULL,*pin_name;
	const char*property="pins";
	unsigned function=UINT_MAX,pin;
	int count,r=0;
	if(!data||!data->pin_variant||!node)return EINVAL;
	count=of_count_string(node,property);
	if(count<0){
		property="groups";
		count=of_count_string(node,property);
	}
	if(count<0)return EINVAL;
	function_name=of_read_string(node,"function",NULL);
	if(function_name){
		r=rk8xx_find_name(data->pin_variant->functions,data->pin_variant->nfunctions,function_name,&function);
		if(r)goto out;
	}
	for(int i=0;i<count;i++){
		if(!(pin_name=of_read_string_index(node,property,i,NULL))){
			r=EINVAL;
			break;
		}
		r=rk8xx_find_name(data->pin_variant->pins,data->pin_variant->npins,pin_name,&pin);
		free(pin_name);
		if(r)break;
		if(function!=UINT_MAX&&(r=rk8xx_pin_set_mux(data,pin,function))!=0)break;
		if(of_count_u8(node,"output-high")>=0){
			r=rk8xx_gpio_set(&data->gpio,pin,true);
			if(!r)r=rk8xx_pin_set_direction(data,pin,false);
			if(r)break;
		}else if(of_count_u8(node,"output-low")>=0){
			r=rk8xx_gpio_set(&data->gpio,pin,false);
			if(!r)r=rk8xx_pin_set_direction(data,pin,false);
			if(r)break;
		}else if(of_count_u8(node,"input-enable")>=0){
			r=rk8xx_pin_set_direction(data,pin,true);
			if(r)break;
		}
	}
out:
	free(function_name);
	return r;
}

static const pinctrl_ops rk8xx_pinctrl_ops={
	.get_groups_count=rk8xx_pinctrl_group_count,
	.get_group_name=rk8xx_pinctrl_group_name,
	.get_group_pins=rk8xx_pinctrl_group_pins,
	.get_functions_count=rk8xx_pinctrl_function_count,
	.get_function_name=rk8xx_pinctrl_function_name,
	.get_function_groups=rk8xx_pinctrl_function_groups,
	.set_mux=rk8xx_pinctrl_set_mux,
	.gpio_request_enable=rk8xx_pinctrl_gpio_request,
	.gpio_set_direction=rk8xx_pinctrl_gpio_direction,
	.pin_config_set=rk8xx_pinctrl_pin_config,
	.dt_node_apply=rk8xx_pinctrl_dt_apply,
};

int rk8xx_unregister_pins(rk8xx_data*data){
	int r;
	if(!data)return EINVAL;
	if(data->gpio.registered&&(r=gpiochip_remove(&data->gpio))!=0)return r;
	if(data->pinctrl){
		if((r=pinctrl_unregister(data->pinctrl))!=0)return r;
		data->pinctrl=NULL;
	}
	return 0;
}

int rk8xx_register_pins(rk8xx_data*data){
	int r;
	if(!data||(data->pin_variant=rk8xx_get_pin_variant(data->variant))==NULL)
		return 0;
	for(unsigned i=0;i<data->pin_variant->npins;i++){
		data->pin_numbers[i]=i;
		data->pin_descs[i]=(pinctrl_pin_desc){.number=i,.name=data->pin_variant->pins[i]};
	}
	data->pinctrl_desc=(pinctrl_desc){
		.name="rk805-pinctrl",
		.pins=data->pin_descs,
		.npins=data->pin_variant->npins,
		.ops=&rk8xx_pinctrl_ops,
	};
	data->pinctrl=pinctrl_register_node(&data->pinctrl_desc,data->dev,data,&data->node);
	if(!data->pinctrl)return errno?:EIO;
	snprintf(data->gpio_label,sizeof(data->gpio_label),"rk8xx-gpio-%d",data->node.node);
	data->gpio=(gpio_chip){
		.label=data->gpio_label,
		.dev=data->dev,
		.ops=&rk8xx_gpio_ops,
		.driver_data=data,
		.ngpio=data->pin_variant->npins,
		.base=-1,
		.of_fdt=of_node_get_fdt(&data->node),
		.of_node=data->node.node,
		.of_node_valid=true,
	};
	if((r=gpiochip_add(&data->gpio))!=0){
		(void)pinctrl_unregister(data->pinctrl);
		data->pinctrl=NULL;
		return r;
	}
	return 0;
}

int rk8xx_apply_default_pins(rk8xx_data*data){
	device consumer;
	if(!data)return EINVAL;
	memzero(&consumer,sizeof(consumer));
	consumer.of=data->node;
	return pinctrl_apply_default(&consumer);
}

static uint64_t rk8xx_clock_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	(void)parent_rate;
	return 32768;
}

static void rk8xx_clock_control(rk8xx_clock*clock,uint16_t*reg,uint8_t*mask){
	if(clock->pmic->variant==RK809||clock->pmic->variant==RK817){
		*reg=0xf2;
		*mask=BIT(7);
	}else{
		*reg=0x20;
		*mask=BIT(0);
	}
}

static int rk8xx_clock_prepare(clk_hw*hw){
	rk8xx_clock*clock=hw?hw->private:NULL;
	uint16_t reg;
	uint8_t mask;
	if(unlikely(!clock||!clock->pmic))return EINVAL;
	rk8xx_clock_control(clock,&reg,&mask);
	return rk8xx_update_bits(clock->pmic,reg,mask,mask);
}

static void rk8xx_clock_unprepare(clk_hw*hw){
	rk8xx_clock*clock=hw?hw->private:NULL;
	uint16_t reg;
	uint8_t mask;
	if(!clock||!clock->pmic)return;
	rk8xx_clock_control(clock,&reg,&mask);
	(void)rk8xx_update_bits(clock->pmic,reg,mask,0);
}

static int rk8xx_clock_is_enabled(clk_hw*hw){
	rk8xx_clock*clock=hw?hw->private:NULL;
	uint16_t reg;
	uint8_t mask,value;
	int r;
	if(unlikely(!clock||!clock->pmic))return EINVAL;
	rk8xx_clock_control(clock,&reg,&mask);
	if((r=rk8xx_read(clock->pmic,reg,&value))!=0)return r;
	return !!(value&mask);
}

static const clk_ops rk8xx_clock_fixed_ops={
	.recalc_rate=rk8xx_clock_rate,
};

static const clk_ops rk8xx_clock_gate_ops={
	.prepare=rk8xx_clock_prepare,
	.unprepare=rk8xx_clock_unprepare,
	.is_enabled=rk8xx_clock_is_enabled,
	.recalc_rate=rk8xx_clock_rate,
};

static bool rk8xx_has_clocks(enum rk8xx_variant variant){
	return variant==RK805||variant==RK808||variant==RK809||
		variant==RK816||variant==RK817||variant==RK818;
}

int rk8xx_unregister_clocks(rk8xx_data*data){
	int r;
	if(!data)return EINVAL;
	if(data->clock_provider.registered&&(r=clk_provider_unregister(&data->clock_provider))!=0)return r;
	if(data->clock_count&&(r=clk_hw_bulk_unregister(data->clock_hws,data->clock_count))!=0)return r;
	data->clock_count=0;
	return 0;
}

int rk8xx_register_clocks(rk8xx_data*data){
	char*name;
	uint32_t cells,count;
	int r;
	if(!rk8xx_has_clocks(data->variant))return 0;
	if((r=of_read_u32(&data->node,"#clock-cells",&cells))!=0)return r;
	/* RK809/RK817 may expose only clkout1 with a zero-cell provider. */
	if(cells>1||(!cells&&data->variant!=RK809&&data->variant!=RK817))
		return EINVAL;
	count=cells?2U:1U;
	strlcpy(data->clock_names[0],"rk808-clkout1",sizeof(data->clock_names[0]));
	strlcpy(data->clock_names[1],"rk808-clkout2",sizeof(data->clock_names[1]));
	for(unsigned i=0;i<count;i++){
		name=of_read_string_index(&data->node,"clock-output-names",(int)i,NULL);
		if(name){
			strlcpy(data->clock_names[i],name,sizeof(data->clock_names[i]));
			free(name);
		}
		data->clocks[i].pmic=data;
		data->clocks[i].hw=(clk_hw){
			.name=data->clock_names[i],
			.ops=i?&rk8xx_clock_gate_ops:&rk8xx_clock_fixed_ops,
			.private=&data->clocks[i],
		};
		data->clock_hws[i]=&data->clocks[i].hw;
		if((r=clk_hw_register(data->clock_hws[i]))!=0)goto fail;
		data->clock_count++;
	}
	data->clock_provider=(clk_provider){
		.dev=data->dev,
		.of_fdt=of_node_get_fdt(&data->node),
		.of_node=data->node.node,
		.of_node_valid=true,
		.clocks=data->clock_hws,
		.num_clocks=count,
		.clock_cells=cells,
	};
	if((r=clk_provider_register(&data->clock_provider))!=0)goto fail;
	return 0;
fail:
	{
		int cleanup=rk8xx_unregister_clocks(data);
		return cleanup?:r;
	}
}

static rk8xx_rail*rdev_to_rail(regulator_dev*rdev){
	return regulator_get_drvdata(rdev);
}

static int rk8xx_enable(regulator_dev*rdev){
	rk8xx_rail*rail=rdev_to_rail(rdev);
	if(rail)return rk8xx_update_bits(rail->pmic,rail->info->enable_reg,rail->info->enable_mask,rail->info->enable_value);
	return EINVAL;
}

static int rk8xx_disable(regulator_dev*rdev){
	rk8xx_rail*rail=rdev_to_rail(rdev);
	if(rail)return rk8xx_update_bits(rail->pmic,rail->info->enable_reg,rail->info->enable_mask,rail->info->disable_value);
	return EINVAL;
}

static int rk8xx_is_enabled(regulator_dev*rdev){
	rk8xx_rail*rail=rdev_to_rail(rdev);
	uint8_t value;
	int r;
	if(!rail)return -EINVAL;
	if((r=rk8xx_read(rail->pmic,rail->info->enable_reg,&value))!=0)return -r;
	if((rail->info->enable_mask&0x0f)&&(rail->info->enable_mask&0xf0)==((rail->info->enable_mask&0x0f)<<4))
		value|=rail->info->enable_mask&0xf0;
	return (value&rail->info->enable_mask)==rail->info->enable_value;
}

static int rk8xx_list_voltage(regulator_dev*rdev,unsigned selector){
	rk8xx_rail*rail=rdev_to_rail(rdev);
	const rk8xx_rail_info*info;
	uint64_t voltage;
	unsigned i;
	if(!rail||(info=rail->info)==NULL||selector>=info->n_voltages)return -EINVAL;
	if(info->ranges){
		for(i=0;i<info->nranges;i++){
			const rk8xx_range*range=&info->ranges[i];
			if(selector<range->min_sel||selector>range->max_sel)continue;
			voltage=(uint64_t)range->min_uV+
				(uint64_t)(selector-range->min_sel)*range->step_uV;
			return voltage>INT_MAX?-ERANGE:(int)voltage;
		}
		return -EINVAL;
	}
	voltage=(uint64_t)info->min_uV+(uint64_t)selector*info->step_uV;
	return voltage>INT_MAX?-ERANGE:(int)voltage;
}

static int rk8xx_get_voltage_sel(regulator_dev*rdev){
	rk8xx_rail*rail=rdev_to_rail(rdev);
	uint8_t value;
	int r;
	if(!rail)return -EINVAL;
	if(!rail->info->vsel_mask)return 0;
	if((r=rk8xx_read(rail->pmic,rail->info->vsel_reg,&value))!=0)return -r;
	return (value&rail->info->vsel_mask)>>rk8xx_mask_shift(rail->info->vsel_mask);
}

static int rk8xx_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	rk8xx_rail*rail=rdev_to_rail(rdev);
	const rk8xx_rail_info*info;
	int r;
	if(!rail||(info=rail->info)==NULL||selector>=info->n_voltages)return EINVAL;
	if(!info->vsel_mask)return selector?EINVAL:0;
	r=rk8xx_update_bits(rail->pmic,info->vsel_reg,info->vsel_mask,(uint8_t)(selector<<rk8xx_mask_shift(info->vsel_mask)));
	if(!r&&info->apply_bit)
		r=rk8xx_update_bits(rail->pmic,info->apply_reg,info->apply_bit,info->apply_bit);
	return r;
}

static int rk8xx_mode_register(rk8xx_rail*rail,uint16_t*reg,uint8_t*mask){
	const rk8xx_rail_info*info;
	if(!rail||!(info=rail->info)||!reg||!mask)return EINVAL;
	if(info->mode_mask){
		*reg=info->mode_reg;
		*mask=info->mode_mask;
		return 0;
	}
	if(
		(rail->pmic->variant==RK809||rail->pmic->variant==RK817)&&
		strncmp(info->name,"DCDC_REG",8)==0&&info->name[8]>='1'&&
		info->name[8]<='4'&&!info->name[9]
	){
		*reg=info->vsel_reg;
		*mask=BIT(7);
		return 0;
	}
	if(rail->pmic->variant==RK816&&(!strcmp(info->name,"dcdc1")||!strcmp(info->name,"dcdc2")||!strcmp(info->name,"dcdc4"))){
		*reg=info->vsel_reg;
		*mask=BIT(7);
		return 0;
	}
	if(rail->pmic->variant==RK801&&info->vsel_mask&&strncmp(info->name,"dcdc",4)==0){
		unsigned id;
		switch(info->name[4]){
			case '1':id=0;break;
			case '2':id=1;break;
			case '4':id=2;break;
			default:return ENOTSUP;
		}
		*reg=0x06;
		*mask=(uint8_t)BIT(id);
		return 0;
	}
	return ENOTSUP;
}

int rk8xx_set_mode(regulator_dev*rdev,unsigned mode){
	rk8xx_rail*rail=rdev_to_rail(rdev);
	uint16_t reg;
	uint8_t mask;
	int r;
	if((r=rk8xx_mode_register(rail,&reg,&mask))!=0)return r;
	if(mode!=REGULATOR_MODE_FAST&&mode!=REGULATOR_MODE_NORMAL)return EINVAL;
	return rk8xx_update_bits(rail->pmic,reg,mask,mode==REGULATOR_MODE_FAST?mask:0);
}

static unsigned rk8xx_get_mode(regulator_dev*rdev){
	rk8xx_rail*rail=rdev_to_rail(rdev);
	uint16_t reg;
	uint8_t mask;
	uint8_t value;
	int r;
	if((r=rk8xx_mode_register(rail,&reg,&mask))!=0){
		errno=r;
		return REGULATOR_MODE_INVALID;
	}
	if((r=rk8xx_read(rail->pmic,reg,&value))!=0){
		errno=r;
		return REGULATOR_MODE_INVALID;
	}
	return value&mask?REGULATOR_MODE_FAST:
		REGULATOR_MODE_NORMAL;
}

const regulator_ops rk8xx_ops={
	.enable=rk8xx_enable,
	.disable=rk8xx_disable,
	.is_enabled=rk8xx_is_enabled,
	.list_voltage=rk8xx_list_voltage,
	.get_voltage_sel=rk8xx_get_voltage_sel,
	.set_voltage_sel=rk8xx_set_voltage_sel,
	.set_mode=rk8xx_set_mode,
	.get_mode=rk8xx_get_mode,
};

bool rk8xx_node_name_equal(const char*node,size_t length,const char*name){
	size_t i,name_len=strlen(name);
	for(i=0;i<length&&node[i]!='@';i++);
	if(i!=name_len)return false;
	for(length=0;length<i;length++){
		char a=node[length],b=name[length];
		if(a>='A'&&a<='Z')a=(char)(a-'A'+'a');
		if(b>='A'&&b<='Z')b=(char)(b-'A'+'a');
		if(a!=b)return false;
	}
	return true;
}

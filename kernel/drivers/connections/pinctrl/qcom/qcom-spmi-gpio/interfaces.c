/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-spmi-gpio.h"

static int pmic_gpio_function_index(const char*name,unsigned*function){
	if(unlikely(!name||!function))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(pmic_gpio_functions);i++)if(!strcmp(name,pmic_gpio_functions[i])){
		*function=i;
		return 0;
	}
	return EINVAL;
}

static int pmic_gpio_parse_dt_config(of_node*node,pmic_gpio_dt_config*config){
	char*function;
	unsigned count;
	int r;
	if(unlikely(!node||!config))return EINVAL;
	*config=(pmic_gpio_dt_config){
		.bias=-1,
		.input=-1,
		.output=-1,
		.level=-1,
		.drive=-1,
	};
	// as in Linux's pinconf, a state may set config only and keep the mux
	if(pmic_gpio_has_property(node,"function")){
		if(!(function=of_read_string(node,"function",NULL)))return EINVAL;
		r=pmic_gpio_function_index(function,&config->function);
		free(function);
		if(r)return r;
		config->function_present=true;
	}
	count=(unsigned)pmic_gpio_has_property(node,"bias-disable")+
		(unsigned)pmic_gpio_has_property(node,"bias-pull-up")+
		(unsigned)pmic_gpio_has_property(node,"bias-pull-down")+
		(unsigned)pmic_gpio_has_property(node,"bias-high-impedance");
	if(count>1)return EINVAL;
	if(pmic_gpio_has_property(node,"bias-disable"))config->bias=0;
	else if(pmic_gpio_has_property(node,"bias-pull-up"))config->bias=1;
	else if(pmic_gpio_has_property(node,"bias-pull-down"))config->bias=2;
	else if(pmic_gpio_has_property(node,"bias-high-impedance"))config->bias=3;
	if((r=pmic_gpio_optional_u32(node,"qcom,pull-up-strength",&config->pull_strength_present,&config->pull_strength))!=0)return r;
	if(config->pull_strength_present&&(config->pull_strength>PMIC_GPIO_PULL_UP_1P5_30||(config->bias>=0&&config->bias!=1)))return EINVAL;
	if(pmic_gpio_has_property(node,"input-enable"))config->input=1;
	if(pmic_gpio_has_property(node,"input-disable")){
		if(config->input>=0)return EINVAL;
		config->input=0;
	}
	if(pmic_gpio_has_property(node,"output-enable"))config->output=1;
	if(pmic_gpio_has_property(node,"output-disable")){
		if(config->output>=0)return EINVAL;
		config->output=0;
	}
	if(pmic_gpio_has_property(node,"output-high"))config->level=1;
	if(pmic_gpio_has_property(node,"output-low")){
		if(config->level>=0)return EINVAL;
		config->level=0;
	}
	if(config->level>=0&&config->output==0)return EINVAL;
	count=(unsigned)pmic_gpio_has_property(node,"drive-push-pull")+
		(unsigned)pmic_gpio_has_property(node,"drive-open-drain")+
		(unsigned)pmic_gpio_has_property(node,"drive-open-source");
	if(count>1)return EINVAL;
	if(pmic_gpio_has_property(node,"drive-push-pull"))config->drive=0;
	else if(pmic_gpio_has_property(node,"drive-open-drain"))config->drive=1;
	else if(pmic_gpio_has_property(node,"drive-open-source"))config->drive=2;
	if((r=pmic_gpio_optional_u32(node,"power-source",&config->power_source_present,&config->power_source))!=0)return r;
	if((r=pmic_gpio_optional_u32(node,"qcom,drive-strength",&config->drive_strength_present,&config->drive_strength))!=0)return r;
	if((r=pmic_gpio_optional_u32(node,"qcom,atest",&config->atest_present,&config->atest))!=0)return r;
	if((r=pmic_gpio_optional_u32(node,"qcom,dtest-buffer",&config->dtest_present,&config->dtest))!=0)return r;
	if(config->drive_strength_present&&config->drive_strength>3U)return EINVAL;
	if(config->atest_present&&(config->atest<1U||config->atest>4U))return EINVAL;
	if(config->dtest_present&&(config->dtest<1U||config->dtest>4U))return EINVAL;
	config->analog_pass=pmic_gpio_has_property(node,"qcom,analog-pass");
	return 0;
}

static int pmic_gpio_apply_dt_pin(pmic_gpio_state*state,unsigned pin,const pmic_gpio_dt_config*config){
	pmic_gpio_pad next;
	uintn_t flags;
	int r=0;
	if(unlikely(!state||!config||pin>=state->npins))return EINVAL;
	if(state->reserved&BIT(pin))return EBUSY;
	flags=spinlock_lock_irqsave(&state->lock);
	next=state->pads[pin],next.enabled=true;
	if(config->function_present&&
		(r=pmic_gpio_function_encode(&next,config->function,&next.function))!=0)goto done;
	// a state with a function sets the analog pass either way; one without only turns it on
	if(config->analog_pass||config->function_present)next.analog_pass=config->analog_pass;
	if(config->bias==0)next.pull=PMIC_GPIO_PULL_DISABLE;
	else if(config->bias==1)next.pull=config->pull_strength_present?
		(uint8_t)config->pull_strength:PMIC_GPIO_PULL_UP_30;
	else if(config->bias==2)next.pull=PMIC_GPIO_PULL_DOWN;
	else if(config->bias==3)next.enabled=false;
	else if(config->pull_strength_present)next.pull=(uint8_t)config->pull_strength;
	if(config->input>=0)next.input_enabled=!!config->input;
	if(config->output>=0)next.output_enabled=!!config->output;
	if(config->level>=0)
		next.output_enabled=true,next.out_value=!!config->level;
	if(config->drive==0)next.buffer_type=PMIC_GPIO_OUT_BUF_CMOS;
	else if(config->drive==1){
		if(!next.have_buffer){
			r=ENOTSUP;
			goto done;
		}
		next.buffer_type=PMIC_GPIO_OUT_BUF_OPEN_DRAIN_NMOS;
	}else if(config->drive==2){
		if(!next.have_buffer){
			r=ENOTSUP;
			goto done;
		}
		next.buffer_type=PMIC_GPIO_OUT_BUF_OPEN_DRAIN_PMOS;
	}
	if(config->power_source_present){
		if(config->power_source>=next.num_sources){
			r=EINVAL;
			goto done;
		}
		next.power_source=(uint8_t)config->power_source;
	}
	if(config->drive_strength_present){
		switch(config->drive_strength){
			case 1:next.strength=PMIC_GPIO_OUT_STRENGTH_HIGH;break;
			case 3:next.strength=PMIC_GPIO_OUT_STRENGTH_LOW;break;
			default:next.strength=(uint8_t)config->drive_strength;break;
		}
	}
	if(config->atest_present){
		if(!next.lv_mv_type){
			r=ENOTSUP;
			goto done;
		}
		next.atest=(uint8_t)config->atest;
	}
	if(config->analog_pass&&!next.lv_mv_type){
		r=ENOTSUP;
		goto done;
	}
	if(config->dtest_present)next.dtest_buffer=(uint8_t)config->dtest;
	if((r=pmic_gpio_commit(state,&next))==0)state->pads[pin]=next;
done:
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

static int pmic_gpio_parse_pin_name(pmic_gpio_state*state,const char*name,unsigned*pin){
	char*end;
	unsigned long physical;
	if(unlikely(!state||!name||!pin||strncmp(name,"gpio",4)))return EINVAL;
	errno=0,physical=strtoul(name+4,&end,10);
	if(errno||end==name+4||*end||physical<PMIC_GPIO_PHYSICAL_OFFSET||physical>state->npins)return EINVAL;
	*pin=(unsigned)physical-PMIC_GPIO_PHYSICAL_OFFSET;
	return 0;
}

static int pmic_gpio_apply_state(pmic_gpio_state*state,of_node*node){
	pmic_gpio_dt_config config;
	char*name;
	unsigned pin;
	int count,r;
	if((count=of_count_string(node,"pins"))<=0)return EINVAL;
	if((r=pmic_gpio_parse_dt_config(node,&config))!=0)return r;
	for(int i=0;i<count;i++){
		if(!(name=of_read_string_index(node,"pins",i,NULL)))return EINVAL;
		r=pmic_gpio_parse_pin_name(state,name,&pin);
		free(name);
		if(r)return r;
		if((r=pmic_gpio_apply_dt_pin(state,pin,&config))!=0)return r;
	}
	return 0;
}

static int pmic_gpio_dt_node_apply(pinctrl_dev*pctldev,of_node*node){
	pmic_gpio_state*state=pinctrl_get_drvdata(pctldev);
	fdt tree;
	int child,r,seen=0;
	if(unlikely(!state||!node||(tree=of_node_get_fdt(node))==NULL))return EINVAL;
	if(of_count_string(node,"pins")>=0)return pmic_gpio_apply_state(state,node);
	fdt_for_each_subnode(child,tree,node->node){
		of_node child_node;
		if(!fdt_is_enabled(tree,child))continue;
		child_node=(of_node){.fdt=node->fdt,.node=child};
		if((r=pmic_gpio_apply_state(state,&child_node))!=0)return r;
		seen++;
	}
	return seen?0:EINVAL;
}

static const pinctrl_ops pmic_gpio_pinctrl_ops={
	.get_groups_count=pmic_gpio_get_groups_count,
	.get_group_name=pmic_gpio_get_group_name,
	.get_group_pins=pmic_gpio_get_group_pins,
	.get_functions_count=pmic_gpio_get_functions_count,
	.get_function_name=pmic_gpio_get_function_name,
	.get_function_groups=pmic_gpio_get_function_groups,
	.set_mux=pmic_gpio_set_mux,
	.pin_config_set=pmic_gpio_pin_config_set,
	.group_config_set=pmic_gpio_group_config_set,
	.dt_node_apply=pmic_gpio_dt_node_apply,
};

static int pmic_gpio_request(gpio_chip*chip,unsigned pin){
	pmic_gpio_state*state=gpiochip_get_data(chip);
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	if(state->reserved&BIT(pin))return EBUSY;
	return pmic_gpio_update_function(state,pin,PMIC_GPIO_FUNC_NORMAL);
}

static int pmic_gpio_get_direction(gpio_chip*chip,unsigned pin){
	pmic_gpio_state*state=gpiochip_get_data(chip);
	pmic_gpio_pad*pad;
	int direction;
	uintn_t flags;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	if(state->reserved&BIT(pin))return EBUSY;
	flags=spinlock_lock_irqsave(&state->lock),pad=&state->pads[pin];
	if(!pad->enabled||pad->analog_pass||(!pad->input_enabled&&!pad->output_enabled))direction=EINVAL;
	else direction=pad->input_enabled?GPIO_DIRECTION_INPUT:GPIO_DIRECTION_OUTPUT;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return direction;
}

int pmic_gpio_set_direction(pmic_gpio_state*state,unsigned pin,bool input,bool value){
	pmic_gpio_pad next;
	uintn_t flags;
	int r;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	if(state->reserved&BIT(pin))return EBUSY;
	flags=spinlock_lock_irqsave(&state->lock);
	next=state->pads[pin],next.enabled=true,next.analog_pass=false;
	next.input_enabled=input,next.output_enabled=!input;
	/* An open-drain or open-source output still samples the line. */
	if(!input)next.input_enabled=next.buffer_type!=PMIC_GPIO_OUT_BUF_CMOS;
	if(!input)next.out_value=value;
	if((r=pmic_gpio_commit(state,&next))==0)state->pads[pin]=next;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

static int pmic_gpio_direction_input(gpio_chip*chip,unsigned pin){
	return pmic_gpio_set_direction(gpiochip_get_data(chip),pin,true,false);
}

static int pmic_gpio_direction_output(gpio_chip*chip,unsigned pin,bool value){
	return pmic_gpio_set_direction(gpiochip_get_data(chip),pin,false,value);
}

static int pmic_gpio_get(gpio_chip*chip,unsigned pin){
	pmic_gpio_state*state=gpiochip_get_data(chip);
	pmic_gpio_pad*pad;
	uint8_t value;
	uintn_t flags;
	int r=0;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	if(state->reserved&BIT(pin))return EBUSY;
	flags=spinlock_lock_irqsave(&state->lock),pad=&state->pads[pin];
	if(!pad->enabled)r=EINVAL;
	else if(pad->input_enabled){
		if((r=pmic_gpio_read(state,pad,PMIC_GPIO_REG_RT_STS,&value))==0)
			pad->out_value=!!(value&PMIC_GPIO_RT_STS_VALUE);
	}
	if(!r)r=pad->out_value?1:0;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

static int pmic_gpio_set(gpio_chip*chip,unsigned pin,bool value){
	pmic_gpio_state*state=gpiochip_get_data(chip);
	pmic_gpio_pad next;
	uintn_t flags;
	int r;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	if(state->reserved&BIT(pin))return EBUSY;
	flags=spinlock_lock_irqsave(&state->lock);
	next=state->pads[pin],next.out_value=value;
	if((r=pmic_gpio_commit(state,&next))==0)state->pads[pin]=next;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

static int pmic_gpio_set_config(gpio_chip*chip,unsigned pin,unsigned flags){
	pmic_gpio_state*state=gpiochip_get_data(chip);
	unsigned bias=!!(flags&GPIO_PULL_UP)+!!(flags&GPIO_PULL_DOWN)+
		!!(flags&GPIO_BIAS_DISABLED);
	if(bias>1)return EINVAL;
	if(flags&GPIO_PULL_UP)return pmic_gpio_configure(state,pin,PIN_CONFIG_BIAS_PULL_UP,1);
	if(flags&GPIO_PULL_DOWN)return pmic_gpio_configure(state,pin,PIN_CONFIG_BIAS_PULL_DOWN,1);
	if(flags&GPIO_BIAS_DISABLED)return pmic_gpio_configure(state,pin,PIN_CONFIG_BIAS_DISABLE,0);
	return 0;
}

int pmic_gpio_of_xlate(gpio_chip*chip,const uint32_t*args,unsigned count,unsigned*offset,unsigned*flags){
	pmic_gpio_state*state=gpiochip_get_data(chip);
	if(unlikely(!state||!args||!offset||count<2||args[0]<1||args[0]>state->npins))return EINVAL;
	*offset=args[0]-PMIC_GPIO_PHYSICAL_OFFSET;
	if(state->reserved&BIT(*offset))return EBUSY;
	if(flags)*flags=args[1];
	return 0;
}

static const gpio_ops pmic_gpio_gpio_ops={
	.request=pmic_gpio_request,
	.get_direction=pmic_gpio_get_direction,
	.direction_input=pmic_gpio_direction_input,
	.direction_output=pmic_gpio_direction_output,
	.get=pmic_gpio_get,
	.set=pmic_gpio_set,
	.set_config=pmic_gpio_set_config,
	.of_xlate=pmic_gpio_of_xlate,
};

static void pmic_gpio_irq_enable(irq_data*data){
	if(data&&data->parent_data&&data->parent_data->chip&&data->parent_data->chip->enable)
		data->parent_data->chip->enable(data->parent_data);
}

static void pmic_gpio_irq_disable(irq_data*data){
	if(data&&data->parent_data&&data->parent_data->chip&&data->parent_data->chip->disable)
		data->parent_data->chip->disable(data->parent_data);
}

static void pmic_gpio_irq_eoi(irq_data*data,uint64_t token){
	if(data&&data->parent_data&&data->parent_data->chip&&data->parent_data->chip->eoi)
		data->parent_data->chip->eoi(data->parent_data,token);
}

static int pmic_gpio_irq_set_type(irq_data*data,irq_type type){
	int r;
	if(unlikely(!data||!data->parent_data||!data->parent_data->chip||!data->parent_data->chip->set_type))return ENOTSUP;
	r=data->parent_data->chip->set_type(data->parent_data,type);
	if(!r)data->parent_data->type=type;
	return r;
}

static int pmic_gpio_irq_set_affinity(irq_data*data,uint64_t mask){
	if(unlikely(!data||!data->parent_data||!data->parent_data->chip||!data->parent_data->chip->set_affinity))return ENOTSUP;
	return data->parent_data->chip->set_affinity(data->parent_data,mask);
}

static int pmic_gpio_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	pmic_gpio_state*state=domain?domain->host_data:NULL;
	if(unlikely(!state||!spec||!hwirq||!type||spec->param_count!=2||spec->param[0]<PMIC_GPIO_PHYSICAL_OFFSET||spec->param[0]>state->npins))return EINVAL;
	*hwirq=spec->param[0]-PMIC_GPIO_PHYSICAL_OFFSET;
	if(state->reserved&BIT(*hwirq))return EBUSY;
	*type=(irq_type)spec->param[1];
	return 0;
}

static int pmic_gpio_irq_map(irq_domain*domain,irq_data*data){
	pmic_gpio_state*state=domain?domain->host_data:NULL;
	irq_fwspec spec={0};
	irq_type parent_type;
	irq_data*parent_data;
	uint64_t parent_hwirq;
	unsigned parent_irq;
	int r;
	if(unlikely(!state||!data||data->hwirq>=state->npins||!state->parent_domain))return EINVAL;
	if(state->reserved&BIT(data->hwirq))return EBUSY;
	spec.fdt=state->parent_domain->fdt,spec.node=state->parent_domain->node;
	spec.param_count=4;
	spec.param[0]=state->spmi.sid;
	spec.param[1]=(uint32_t)state->pid_base+(uint32_t)data->hwirq;
	spec.param[2]=0,spec.param[3]=data->type;
	if((r=irq_domain_translate(state->parent_domain,&spec,&parent_hwirq,&parent_type))!=0)return r;
	if((r=irq_domain_create_mapping(state->parent_domain,parent_hwirq,parent_type,&parent_irq))!=0)return r;
	if(!(parent_data=irq_get_data(parent_irq)))return EPROBE_DEFER;
	data->parent_data=parent_data,data->chip=&state->irqchip,data->chip_data=state;
	if(data->type!=IRQ_TYPE_NONE)return pmic_gpio_irq_set_type(data,data->type);
	return 0;
}

static const irq_domain_ops pmic_gpio_irq_domain_ops={
	.translate=pmic_gpio_irq_translate,
	.map=pmic_gpio_irq_map,
};

static void pmic_gpio_cleanup(pmic_gpio_state*state){
	if(!state)return;
	if(state->gpio.registered)(void)gpiochip_remove(&state->gpio);
	if(state->pctldev){
		(void)pinctrl_unregister(state->pctldev);
		state->pctldev=NULL;
	}
	if(state->domain){
		(void)irq_domain_dispose_mappings(state->domain);
		(void)irq_domain_remove(state->domain);
		state->domain=NULL;
	}
	free(state->pins),state->pins=NULL;
	free(state->pads),state->pads=NULL;
}

int pmic_gpio_probe(device*dev){
	pmic_gpio_state*state;
	of_node parent;
	uint32_t base;
	unsigned owned=0;
	int r;
	if(unlikely(!dev||!(state=dev->data)))return EINVAL;
	memzero(state,sizeof(*state)),state->dev=dev;
	if((r=pmic_gpio_parse_layout(dev,&state->npins,&state->reserved))!=0)return r;
	spinlock_init(&state->lock);
	if(of_read_u32(&dev->of,"reg",&base)!=0)return EINVAL;
	if(base>UINT16_MAX||(base&0xffU)||base+(state->npins-1U)*PMIC_GPIO_ADDRESS_RANGE+PMIC_GPIO_REG_LV_MV_ANA_PASS_THRU_SEL>UINT16_MAX)return EINVAL;
	state->base=(uint16_t)base,state->pid_base=(uint8_t)(base>>8);
	state->pads=zalloc(state->npins*sizeof(*state->pads));
	state->pins=zalloc(state->npins*sizeof(*state->pins));
	if(!state->pads||!state->pins){
		r=ENOMEM;
		goto fail;
	}
	for(unsigned i=0;i<state->npins;i++){
		state->pads[i].base=(uint16_t)(base+i*PMIC_GPIO_ADDRESS_RANGE);
		state->pins[i]=(pinctrl_pin_desc){.number=i,.name=pmic_gpio_groups[i]};
		if(state->reserved&BIT(i))continue;
		r=spmi_device_init_at(dev,&state->spmi,state->pads[i].base);
		if(r==ENODEV){state->reserved|=BIT(i);continue;}
		if(r)goto fail;
		if((r=pmic_gpio_populate(state,&state->pads[i]))!=0){
			dev_err(dev,"invalid PMIC GPIO%u peripheral at %#x",i+1,state->pads[i].base);
			goto fail;
		}
		owned++;
	}
	if(!owned){r=ENODEV;goto fail;}
	if((r=of_irq_get_parent(&dev->of,&parent))!=0)goto fail;
	state->parent_domain=irq_domain_find(of_node_get_fdt(&parent),parent.node);
	if(!state->parent_domain){
		r=EPROBE_DEFER;
		goto fail;
	}
	state->irqchip=(irq_chip){
		.name="qcom-spmi-gpio",
		.data=state,
		.enable=pmic_gpio_irq_enable,
		.disable=pmic_gpio_irq_disable,
		.eoi=pmic_gpio_irq_eoi,
		.set_type=pmic_gpio_irq_set_type,
		.set_affinity=pmic_gpio_irq_set_affinity,
	};
	state->domain=irq_domain_create(
		"qcom-spmi-gpio",of_node_get_fdt(&dev->of),
		dev->of.node,state->npins,&state->irqchip,&pmic_gpio_irq_domain_ops,
		state,state->parent_domain,0
	);
	if(!state->domain){
		r=errno?:ENOMEM;
		goto fail;
	}
	state->desc=(pinctrl_desc){
		.name=dev->id,
		.pins=state->pins,
		.npins=state->npins,
		.ops=&pmic_gpio_pinctrl_ops,
	};
	state->pctldev=pinctrl_register_node(&state->desc,dev,state,&dev->of);
	if(!state->pctldev){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail;
	state->gpio=(gpio_chip){
		.label=dev->id,
		.dev=dev,
		.of_fdt=of_node_get_fdt(&dev->of),
		.of_node=dev->of.node,
		.ops=&pmic_gpio_gpio_ops,
		.driver_data=state,
		.ngpio=state->npins,
		.base=-1,
		.of_node_valid=true,
	};
	if((r=gpiochip_add(&state->gpio))!=0)goto fail;
	dev_info(
		dev,"Qualcomm SPMI GPIO: SID %u, %u pins at %#x",
		state->spmi.sid,state->npins,state->base
	);
	return 0;
fail:
	pmic_gpio_cleanup(state);
	return r;
}

// SPDX-License-Identifier: LGPL-3.0-or-later
#include"qcom-spmi-mpp.h"

static int pmic_mpp_function_index(const char*name,unsigned*function){
	if(unlikely(!name||!function))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(pmic_mpp_functions);i++)
		if(!strcmp(name,pmic_mpp_functions[i])){
			*function=i;
			return 0;
		}
	return EINVAL;
}

static bool pmic_mpp_has_property(of_node*node,const char*name){
	return of_count_u8(node,name)>=0;
}

static int pmic_mpp_optional_u32(of_node*node,const char*name,bool*present,uint32_t*value){
	if(!pmic_mpp_has_property(node,name)){
		*present=false;
		return 0;
	}
	*present=true;
	return of_read_u32(node,name,value)==0?0:EINVAL;
}

static int pmic_mpp_parse_dt_config(of_node*node,pmic_mpp_dt_config*config){
	char*function;
	unsigned count;
	int r;
	if(unlikely(!node||!config))return EINVAL;
	*config=(pmic_mpp_dt_config){.bias=-1,.input=-1,.level=-1};
	if(!(function=of_read_string(node,"function",NULL)))return EINVAL;
	r=pmic_mpp_function_index(function,&config->function);
	free(function);
	if(r)return r;
	count=(unsigned)pmic_mpp_has_property(node,"bias-disable")+
		(unsigned)pmic_mpp_has_property(node,"bias-pull-up")+
		(unsigned)pmic_mpp_has_property(node,"bias-high-impedance");
	if(count>1)return EINVAL;
	if(pmic_mpp_has_property(node,"bias-disable"))config->bias=0;
	else if(pmic_mpp_has_property(node,"bias-pull-up"))config->bias=1;
	else if(pmic_mpp_has_property(node,"bias-high-impedance"))config->bias=2;
	if(pmic_mpp_has_property(node,"input-enable"))config->input=1;
	if(pmic_mpp_has_property(node,"input-disable")){
		if(config->input>=0)return EINVAL;
		config->input=0;
	}
	if(pmic_mpp_has_property(node,"output-high"))config->level=1;
	if(pmic_mpp_has_property(node,"output-low")){
		if(config->level>=0)return EINVAL;
		config->level=0;
	}
	if((r=pmic_mpp_optional_u32(node,"power-source",
		&config->power_source_present,&config->power_source))!=0)return r;
	if((r=pmic_mpp_optional_u32(node,"qcom,amux-route",
		&config->amux_present,&config->amux_route))!=0)return r;
	if((r=pmic_mpp_optional_u32(node,"qcom,analog-level",
		&config->aout_present,&config->analog_level))!=0)return r;
	if((r=pmic_mpp_optional_u32(node,"qcom,dtest",&config->dtest_present,&config->dtest))!=0)return r;
	if(config->amux_present&&config->amux_route>=PMIC_MPP_AMUX_ROUTE_ABUS4)return EINVAL;
	if(config->aout_present&&config->analog_level>7U)return EINVAL;
	if(config->dtest_present&&(config->dtest<1U||config->dtest>4U))return EINVAL;
	config->paired_present=pmic_mpp_has_property(node,"qcom,paired");
	config->paired=config->paired_present;
	return 0;
}

static int pmic_mpp_apply_dt_pin(pmic_mpp_state*state,unsigned pin,const pmic_mpp_dt_config*config){
	pmic_mpp_pad next;
	uintn_t flags;
	int r=0;
	if(unlikely(!state||!config||pin>=state->npins))return EINVAL;
	flags=spinlock_lock_irqsave(&state->lock);
	next=state->pads[pin],next.enabled=true,next.function=(uint8_t)config->function;
	if(config->bias==0)next.pullup=PMIC_MPP_PULL_UP_OPEN;
	else if(config->bias==1)next.pullup=PMIC_MPP_PULL_UP_30KOHM;
	else if(config->bias==2)next.enabled=false;
	if(config->input>=0)next.input_enabled=!!config->input;
	if(config->level>=0)next.output_enabled=true,next.out_value=!!config->level;
	if(config->power_source_present){
		if(config->power_source>=next.num_sources){
			r=EINVAL;
			goto done;
		}
		next.power_source=(uint8_t)config->power_source;
	}
	if(config->amux_present)next.amux_input=(uint8_t)config->amux_route;
	if(config->aout_present)next.aout_level=(uint8_t)config->analog_level;
	if(config->dtest_present)next.dtest=(uint8_t)config->dtest;
	if(config->paired_present)next.paired=config->paired;
	if((r=pmic_mpp_commit(state,&next))==0)state->pads[pin]=next;
done:
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

static int pmic_mpp_parse_pin_name(pmic_mpp_state*state,const char*name,unsigned*pin){
	char*end;
	unsigned long physical;
	if(unlikely(!state||!name||!pin||strncmp(name,"mpp",3)))return EINVAL;
	errno=0,physical=strtoul(name+3,&end,10);
	if(errno||end==name+3||*end||physical<PMIC_MPP_PHYSICAL_OFFSET||
		physical>state->npins)return EINVAL;
	*pin=(unsigned)physical-PMIC_MPP_PHYSICAL_OFFSET;
	return 0;
}

int pmic_mpp_apply_state(pmic_mpp_state*state,of_node*node){
	pmic_mpp_dt_config config;
	char*name;
	unsigned pin;
	int count,r;
	if((count=of_count_string(node,"pins"))<=0)return EINVAL;
	if((r=pmic_mpp_parse_dt_config(node,&config))!=0)return r;
	for(int i=0;i<count;i++){
		if(!(name=of_read_string_index(node,"pins",i,NULL)))return EINVAL;
		r=pmic_mpp_parse_pin_name(state,name,&pin);
		free(name);
		if(r)return r;
		if((r=pmic_mpp_apply_dt_pin(state,pin,&config))!=0)return r;
	}
	return 0;
}

static int pmic_mpp_dt_node_apply(pinctrl_dev*pctldev,of_node*node){
	pmic_mpp_state*state=pinctrl_get_drvdata(pctldev);
	fdt tree;
	int child,r,seen=0;
	if(unlikely(!state||!node||(tree=of_node_get_fdt(node))==NULL))return EINVAL;
	if(of_count_string(node,"pins")>=0)return pmic_mpp_apply_state(state,node);
	fdt_for_each_subnode(child,tree,node->node){
		of_node child_node;
		if(!fdt_is_enabled(tree,child))continue;
		child_node=(of_node){.fdt=node->fdt,.node=child};
		if((r=pmic_mpp_apply_state(state,&child_node))!=0)return r;
		seen++;
	}
	return seen?0:EINVAL;
}

static int pmic_mpp_request(gpio_chip*chip,unsigned pin){
	pmic_mpp_state*state=gpiochip_get_data(chip);
	return unlikely(!state||pin>=state->npins)?EINVAL:0;
}

static int pmic_mpp_get_direction(gpio_chip*chip,unsigned pin){
	pmic_mpp_state*state=gpiochip_get_data(chip);
	pmic_mpp_pad*pad;
	int direction;
	uintn_t flags;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	flags=spinlock_lock_irqsave(&state->lock),pad=&state->pads[pin];
	if(!pad->enabled||(!pad->input_enabled&&!pad->output_enabled))direction=EINVAL;
	else direction=pad->input_enabled?GPIO_DIRECTION_INPUT:GPIO_DIRECTION_OUTPUT;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return direction;
}

static int pmic_mpp_direction_input(gpio_chip*chip,unsigned pin){
	return pmic_mpp_set_direction(gpiochip_get_data(chip),pin,true,false);
}

static int pmic_mpp_direction_output(gpio_chip*chip,unsigned pin,bool value){
	return pmic_mpp_set_direction(gpiochip_get_data(chip),pin,false,value);
}

static int pmic_mpp_get(gpio_chip*chip,unsigned pin){
	pmic_mpp_state*state=gpiochip_get_data(chip);
	pmic_mpp_pad*pad;
	uint8_t value;
	uintn_t flags;
	int r=0;
	if(unlikely(!state||pin>=state->npins))return EINVAL;
	flags=spinlock_lock_irqsave(&state->lock),pad=&state->pads[pin];
	if(!pad->enabled)r=EINVAL;
	else if(pad->input_enabled){
		if((r=pmic_mpp_read(state,pad,PMIC_MPP_REG_RT_STS,&value))==0)
			pad->out_value=!!(value&PMIC_MPP_RT_STS_VALUE);
	}
	if(!r)r=pad->out_value?1:0;
	spinlock_unlock_irqrestore(&state->lock,flags);
	return r;
}

static int pmic_mpp_set(gpio_chip*chip,unsigned pin,bool value){
	return pmic_mpp_configure(gpiochip_get_data(chip),pin,PIN_CONFIG_OUTPUT,value?1U:0U);
}

static int pmic_mpp_set_config(gpio_chip*chip,unsigned pin,unsigned flags){
	pmic_mpp_state*state=gpiochip_get_data(chip);
	unsigned bias=!!(flags&GPIO_PULL_UP)+!!(flags&GPIO_PULL_DOWN)+
		!!(flags&GPIO_BIAS_DISABLED);
	if(bias>1)return EINVAL;
	if(flags&GPIO_PULL_UP)return pmic_mpp_configure(state,pin,PIN_CONFIG_BIAS_PULL_UP,30000);
	if(flags&GPIO_PULL_DOWN)return ENOTSUP;
	if(flags&GPIO_BIAS_DISABLED)return pmic_mpp_configure(state,pin,PIN_CONFIG_BIAS_DISABLE,0);
	return 0;
}

static int pmic_mpp_pinctrl_set_mux(pinctrl_dev*pctldev,unsigned function,unsigned group){
	return pmic_mpp_set_mux(pinctrl_get_drvdata(pctldev),group,function);
}

int pmic_mpp_of_xlate(gpio_chip*chip,const uint32_t*args,unsigned count,
	unsigned*offset,unsigned*flags){
	pmic_mpp_state*state=gpiochip_get_data(chip);
	if(unlikely(!state||!args||!offset||count<2||
		args[0]<PMIC_MPP_PHYSICAL_OFFSET||args[0]>state->npins))return EINVAL;
	*offset=args[0]-PMIC_MPP_PHYSICAL_OFFSET;
	if(flags)*flags=args[1];
	return 0;
}

static const gpio_ops pmic_mpp_gpio_ops={
	.request=pmic_mpp_request,
	.get_direction=pmic_mpp_get_direction,
	.direction_input=pmic_mpp_direction_input,
	.direction_output=pmic_mpp_direction_output,
	.get=pmic_mpp_get,
	.set=pmic_mpp_set,
	.set_config=pmic_mpp_set_config,
	.of_xlate=pmic_mpp_of_xlate,
};

static void pmic_mpp_irq_enable(irq_data*data){
	if(data&&data->parent_data&&data->parent_data->chip&&data->parent_data->chip->enable)
		data->parent_data->chip->enable(data->parent_data);
}

static void pmic_mpp_irq_disable(irq_data*data){
	if(data&&data->parent_data&&data->parent_data->chip&&data->parent_data->chip->disable)
		data->parent_data->chip->disable(data->parent_data);
}

static void pmic_mpp_irq_eoi(irq_data*data,uint64_t token){
	if(data&&data->parent_data&&data->parent_data->chip&&data->parent_data->chip->eoi)
		data->parent_data->chip->eoi(data->parent_data,token);
}

static int pmic_mpp_irq_set_type(irq_data*data,irq_type type){
	int r;
	if(unlikely(!data||!data->parent_data||!data->parent_data->chip||
		!data->parent_data->chip->set_type))return ENOTSUP;
	r=data->parent_data->chip->set_type(data->parent_data,type);
	if(!r)data->parent_data->type=type;
	return r;
}

static int pmic_mpp_irq_set_affinity(irq_data*data,uint64_t mask){
	if(unlikely(!data||!data->parent_data||!data->parent_data->chip||
		!data->parent_data->chip->set_affinity))return ENOTSUP;
	return data->parent_data->chip->set_affinity(data->parent_data,mask);
}

int pmic_mpp_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	pmic_mpp_state*state=domain?domain->host_data:NULL;
	if(unlikely(!state||!spec||!hwirq||!type||spec->param_count!=2||
		spec->param[0]<PMIC_MPP_PHYSICAL_OFFSET||spec->param[0]>state->npins))return EINVAL;
	*hwirq=spec->param[0]-PMIC_MPP_PHYSICAL_OFFSET;
	*type=(irq_type)spec->param[1];
	return 0;
}

static int pmic_mpp_irq_map(irq_domain*domain,irq_data*data){
	pmic_mpp_state*state=domain?domain->host_data:NULL;
	irq_fwspec spec={0};
	irq_type parent_type;
	irq_data*parent_data;
	uint64_t parent_hwirq;
	uint32_t pid;
	unsigned parent_irq;
	int r;
	if(unlikely(!state||!data||data->hwirq>=state->npins||!state->parent_domain))return EINVAL;
	if((r=pmic_mpp_parent_hwirq((unsigned)data->hwirq,&pid))!=0)return r;
	spec.fdt=state->parent_domain->fdt,spec.node=state->parent_domain->node;
	spec.param_count=4;
	spec.param[0]=state->spmi.sid;
	spec.param[1]=pid;
	spec.param[2]=0,spec.param[3]=data->type;
	if((r=irq_domain_translate(state->parent_domain,&spec,&parent_hwirq,&parent_type))!=0)return r;
	if((r=irq_domain_create_mapping(
		state->parent_domain,parent_hwirq,parent_type,&parent_irq
	))!=0)return r;
	if(!(parent_data=irq_get_data(parent_irq)))return EPROBE_DEFER;
	data->parent_data=parent_data,data->chip=&state->irqchip,data->chip_data=state;
	if(data->type!=IRQ_TYPE_NONE)return pmic_mpp_irq_set_type(data,data->type);
	return 0;
}

static const irq_domain_ops pmic_mpp_irq_domain_ops={
	.translate=pmic_mpp_irq_translate,
	.map=pmic_mpp_irq_map,
};

static const pinctrl_ops pmic_mpp_pinctrl_ops={
	.get_groups_count=pmic_mpp_get_groups_count,
	.get_group_name=pmic_mpp_get_group_name,
	.get_group_pins=pmic_mpp_get_group_pins,
	.get_functions_count=pmic_mpp_get_functions_count,
	.get_function_name=pmic_mpp_get_function_name,
	.get_function_groups=pmic_mpp_get_function_groups,
	.set_mux=pmic_mpp_pinctrl_set_mux,
	.pin_config_set=pmic_mpp_pin_config_set,
	.group_config_set=pmic_mpp_group_config_set,
	.dt_node_apply=pmic_mpp_dt_node_apply,
};

void pmic_mpp_cleanup(pmic_mpp_state*state){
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

int pmic_mpp_probe(device*dev){
	pmic_mpp_state*state;
	of_node parent;
	uint32_t base;
	unsigned npins;
	int r;
	if(unlikely(!dev||!(state=dev->data)||!dev->of.match))return EINVAL;
	memzero(state,sizeof(*state)),state->dev=dev;
	npins=(unsigned)(uintptr_t)dev->of.match->data;
	if(!npins||npins>PMIC_MPP_MAX_PINS)return ERANGE;
	state->npins=npins;
	spinlock_init(&state->lock);
	if((r=spmi_device_init(dev,&state->spmi))!=0)return r;
	if(of_read_u32(&dev->of,"reg",&base)!=0)return EINVAL;
	if(base>UINT16_MAX||(base&0xffU)||
		base+(state->npins-1U)*PMIC_MPP_ADDRESS_RANGE+PMIC_MPP_REG_SINK_CTL>UINT16_MAX)return EINVAL;
	state->base=(uint16_t)base;
	state->pads=zalloc(state->npins*sizeof(*state->pads));
	state->pins=zalloc(state->npins*sizeof(*state->pins));
	if(!state->pads||!state->pins){
		r=ENOMEM;
		goto fail;
	}
	for(unsigned i=0;i<state->npins;i++){
		state->pads[i].base=(uint16_t)(base+i*PMIC_MPP_ADDRESS_RANGE);
		state->pins[i]=(pinctrl_pin_desc){.number=i,.name=pmic_mpp_groups[i]};
		if((r=pmic_mpp_populate(state,&state->pads[i]))!=0){
			dev_err(dev,"invalid PMIC MPP%u peripheral at %#x",i+1,state->pads[i].base);
			goto fail;
		}
	}
	if((r=of_irq_get_parent(&dev->of,&parent))!=0)goto fail;
	state->parent_domain=irq_domain_find(of_node_get_fdt(&parent),parent.node);
	if(!state->parent_domain){
		r=EPROBE_DEFER;
		goto fail;
	}
	state->irqchip=(irq_chip){
		.name="qcom-spmi-mpp",
		.data=state,
		.enable=pmic_mpp_irq_enable,
		.disable=pmic_mpp_irq_disable,
		.eoi=pmic_mpp_irq_eoi,
		.set_type=pmic_mpp_irq_set_type,
		.set_affinity=pmic_mpp_irq_set_affinity,
	};
	state->domain=irq_domain_create(
		"qcom-spmi-mpp",of_node_get_fdt(&dev->of),
		dev->of.node,state->npins,&state->irqchip,&pmic_mpp_irq_domain_ops,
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
		.ops=&pmic_mpp_pinctrl_ops,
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
		.ops=&pmic_mpp_gpio_ops,
		.driver_data=state,
		.ngpio=state->npins,
		.base=-1,
		.of_node_valid=true,
	};
	if((r=gpiochip_add(&state->gpio))!=0)goto fail;
	dev_info(
		dev,"Qualcomm SPMI MPP: SID %u, %u pins at %#x",
		state->spmi.sid,state->npins,state->base
	);
	return 0;
fail:
	pmic_mpp_cleanup(state);
	return r;
}

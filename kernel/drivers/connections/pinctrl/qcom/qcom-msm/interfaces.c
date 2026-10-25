/* SPDX-License-Identifier: GPL-2.0-only */
#include"msm-pinctrl-private.h"

int msm_irq_map(irq_domain*domain,irq_data*data){
	msm_pinctrl*p=domain?domain->host_data:NULL;
	const struct msm_gpio_wakeirq_map*map;
	const struct msm_pingroup*g;
	uint32_t saved_ctl,saved_io;
	unsigned pin,parent_irq=IRQ_SPURIOUS;
	bool parent_created=false,saved_ever;
	int r;
	if(unlikely(!p||!data||data->hwirq>=p->soc->ngpios))return EINVAL;
	pin=(unsigned)data->hwirq,g=&p->soc->groups[pin];
	if(p->reserved[pin]||!msm_irq_capable(g))return EINVAL;
	saved_ctl=msm_read(p,g,g->ctl_reg);
	saved_io=msm_read(p,g,g->io_reg);
	saved_ever=p->ever_gpio[pin];
	data->chip=&p->irqchip,data->chip_data=p;
	map=msm_wake_map(p,pin);
	if(map&&p->wakeup_domain&&map->wakeirq<p->wakeup_domain->hwirq_max){
		parent_irq=irq_find_mapping(p->wakeup_domain,map->wakeirq);
		if(parent_irq==IRQ_SPURIOUS){
			r=irq_domain_create_mapping(p->wakeup_domain,map->wakeirq,data->type,&parent_irq);
			/* Some mainline wake maps name an un-routed PDC range hole. */
			if(r==ENOENT)goto summary;
			if(r)return r;
			parent_created=true;
		}
		if(!(data->parent_data=irq_get_data(parent_irq))){
			r=EPROBE_DEFER;
			goto fail;
		}
		p->irq_direct[pin]=true;
		if((r=msm_wakeup_transfer_acquire(p,pin))!=0)goto fail;
	}
summary:
	if(g->nfuncs&&(r=msm_set_mux_position(p,pin,p->soc->gpio_func))!=0)goto fail;
	if((r=msm_gpio_direction_input_raw(p,pin))!=0)goto fail;
	if(data->type!=IRQ_TYPE_NONE&&(r=msm_gpio_irq_set_type(data,data->type))!=0)goto fail;
	return 0;
fail:
	if(g->nfuncs){
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		msm_write(p,g,g->ctl_reg,saved_ctl);
		msm_write(p,g,g->io_reg,saved_io);
		p->ever_gpio[pin]=saved_ever;
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	msm_wakeup_transfer_release(p,pin);
	p->irq_direct[pin]=false;
	data->parent_data=NULL;
	if(parent_created&&parent_irq!=IRQ_SPURIOUS)
		(void)irq_domain_dispose_mapping(parent_irq);
	return r;
}

void msm_irq_unmap(irq_domain*domain,irq_data*data){
	msm_pinctrl*p=domain?domain->host_data:NULL;
	unsigned pin;
	if(!p||!data||data->hwirq>=p->soc->ngpios)return;
	pin=(unsigned)data->hwirq;
	if(p->irq_active[pin])msm_irq_disable_line(p,data);
	msm_wakeup_transfer_release(p,pin);
	p->irq_active[pin]=false;
	p->irq_summary_enabled[pin]=false;
	p->irq_direct[pin]=false;
	p->irq_dual_edge[pin]=false;
	p->irq_masked_for_mux[pin]=false;
}

const irq_domain_ops msm_irq_domain_ops={
	.translate=msm_irq_translate,
	.map=msm_irq_map,
	.unmap=msm_irq_unmap,
};

bool msm_irq_cascade(unsigned irq,void*arg){
	msm_pinctrl*p=arg;
	bool handled=false;
	(void)irq;
	if(unlikely(!p||!p->domain))return false;
	for(unsigned pin=0;pin<p->soc->ngpios;pin++){
		const struct msm_pingroup*g;
		uint32_t status;
		if(!p->irq_summary_enabled[pin])continue;
		g=&p->soc->groups[pin];
		status=msm_read(p,g,g->intr_status_reg);
		if(!(status&BIT(g->intr_status_bit)))continue;
		(void)irq_dispatch_domain(p->domain,pin,pin);
		handled=true;
	}
	/* The shared level line may deassert between the parent ack and scan. */
	(void)handled;
	return true;
}

static void msm_mask_for_mux(msm_pinctrl*p,unsigned pin,bool gpio_mode){
	irq_data*data;
	if(pin>=p->soc->ngpios||!p->irq_active[pin])return;
	data=msm_irq_data_for_pin(p,pin);
	if(!data)return;
	if(!gpio_mode&&!p->irq_masked_for_mux[pin]){
		msm_irq_disable_line(p,data);
		p->irq_masked_for_mux[pin]=true;
	}else if(gpio_mode&&p->irq_masked_for_mux[pin]){
		if(!p->irq_direct[pin]){
			const struct msm_pingroup*g=&p->soc->groups[pin];
			uintn_t flags=spinlock_lock_irqsave(&p->lock);
			msm_ack_irq_locked(p,g);
			spinlock_unlock_irqrestore(&p->lock,flags);
		}
		p->irq_masked_for_mux[pin]=false;
		msm_irq_enable_line(p,data);
	}
}

int msm_set_mux_position(msm_pinctrl*p,unsigned group,unsigned position){
	const struct msm_pingroup*g;
	uint32_t value,mask;
	bool gpio_mode;
	uintn_t flags;
	if(unlikely(!p||group>=p->soc->ngroups))return EINVAL;
	g=&p->soc->groups[group];
	if(g->mux_bit<0||!g->nfuncs||position>=g->nfuncs)return ENOTSUP;
	mask=msm_mux_mask(g->nfuncs);
	if(position>mask)return EINVAL;
	gpio_mode=position==p->soc->gpio_func;
	msm_mask_for_mux(p,group,gpio_mode);
	flags=spinlock_lock_irqsave(&p->lock);
	value=msm_read(p,g,g->ctl_reg);
	if(gpio_mode&&g->oe_bit>=0&&g->in_bit>=0&&g->out_bit>=0&&(value&BIT(g->oe_bit))&&!p->ever_gpio[group]){
		uint32_t io=msm_read(p,g,g->io_reg);
		if(io&BIT(g->in_bit))io|=BIT(g->out_bit);
		else io&=~BIT(g->out_bit);
		msm_write(p,g,g->io_reg,io);
		p->ever_gpio[group]=true;
	}
	if(p->soc->egpio_func&&position==p->soc->egpio_func){
		if(g->egpio_present<=0||g->egpio_enable<=0||!(value&BIT(g->egpio_present))){
			spinlock_unlock_irqrestore(&p->lock,flags);
			return ENOTSUP;
		}
		value&=~BIT(g->egpio_enable);
	}else{
		value&=~(mask<<g->mux_bit);
		value|=position<<g->mux_bit;
		if(p->soc->egpio_func&&g->egpio_present>0&&g->egpio_enable>0&&(value&BIT(g->egpio_present)))
			value|=BIT(g->egpio_enable);
	}
	msm_write(p,g,g->ctl_reg,value);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

int msm_set_mux_selector(msm_pinctrl*p,unsigned function,unsigned group){
	unsigned position;
	int r;
	if(unlikely(!p||function>=p->soc->nfunctions||group>=p->soc->ngroups))return EINVAL;
	if((r=msm_mux_position(&p->soc->groups[group],function,&position))!=0)return r;
	return msm_set_mux_position(p,group,position);
}

int msm_set_output(msm_pinctrl*p,const struct msm_pingroup*g,bool value,bool enable){
	uint32_t reg;
	uintn_t flags;
	if(g->out_bit<0)return ENOTSUP;
	flags=spinlock_lock_irqsave(&p->lock);
	reg=msm_read(p,g,g->io_reg);
	if(value)reg|=BIT(g->out_bit);else reg&=~BIT(g->out_bit);
	msm_write(p,g,g->io_reg,reg);
	if(enable&&g->oe_bit>=0){
		reg=msm_read(p,g,g->ctl_reg)|BIT(g->oe_bit);
		msm_write(p,g,g->ctl_reg,reg);
	}
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

int msm_set_oe(msm_pinctrl*p,const struct msm_pingroup*g,bool enable){
	uint32_t value;
	uintn_t flags;
	if(g->oe_bit<0)return enable&&g->out_bit>=0?0:ENOTSUP;
	flags=spinlock_lock_irqsave(&p->lock);
	value=msm_read(p,g,g->ctl_reg);
	if(enable)value|=BIT(g->oe_bit);else value&=~BIT(g->oe_bit);
	msm_write(p,g,g->ctl_reg,value);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

int msm_config_group(msm_pinctrl*p,unsigned group,enum pin_config_param param,uint32_t argument){
	const struct msm_pingroup*g;
	uint32_t value,mask,encoded;
	uintn_t flags;
	if(unlikely(!p||group>=p->soc->ngroups))return EINVAL;
	g=&p->soc->groups[group];
	switch(param){
		case PIN_CONFIG_BIAS_DISABLE:encoded=MSM_NO_PULL;break;
		case PIN_CONFIG_BIAS_PULL_DOWN:encoded=MSM_PULL_DOWN;break;
		case PIN_CONFIG_BIAS_BUS_HOLD:
			if(p->soc->pull_no_keeper)return ENOTSUP;
			encoded=MSM_KEEPER;break;
		case PIN_CONFIG_BIAS_PULL_UP:
			encoded=p->soc->pull_no_keeper?MSM_KEEPER:MSM_PULL_UP;break;
		case PIN_CONFIG_DRIVE_STRENGTH:
			if(argument<2||argument>16||(argument&1U)||g->drv_bit<0)return EINVAL;
			encoded=argument/2U-1U;
			flags=spinlock_lock_irqsave(&p->lock);
			value=msm_read(p,g,g->ctl_reg);
			value=(value&~(7U<<g->drv_bit))|(encoded<<g->drv_bit);
			msm_write(p,g,g->ctl_reg,value);
			spinlock_unlock_irqrestore(&p->lock,flags);
			return 0;
		case PIN_CONFIG_DRIVE_OPEN_DRAIN:
		case PIN_CONFIG_DRIVE_PUSH_PULL:
			if(g->od_bit<=0)return ENOTSUP;
			flags=spinlock_lock_irqsave(&p->lock);
			value=msm_read(p,g,g->ctl_reg);
			if(param==PIN_CONFIG_DRIVE_OPEN_DRAIN&&argument)value|=BIT(g->od_bit);
			else value&=~BIT(g->od_bit);
			msm_write(p,g,g->ctl_reg,value);
			spinlock_unlock_irqrestore(&p->lock,flags);
			return 0;
		case PIN_CONFIG_INPUT_ENABLE:
			return msm_set_oe(p,g,false);
		case PIN_CONFIG_INPUT_DISABLE:return ENOTSUP;
		case PIN_CONFIG_OUTPUT_ENABLE:return msm_set_oe(p,g,!!argument);
		case PIN_CONFIG_OUTPUT_DISABLE:return msm_set_oe(p,g,false);
		case PIN_CONFIG_OUTPUT:return msm_set_output(p,g,!!argument,true);
		default:return ENOTSUP;
	}
	if(g->pull_bit<0)return ENOTSUP;
	mask=3U<<g->pull_bit;
	flags=spinlock_lock_irqsave(&p->lock);
	value=msm_read(p,g,g->ctl_reg);
	value=(value&~mask)|(encoded<<g->pull_bit);
	msm_write(p,g,g->ctl_reg,value);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

int msm_get_groups_count(pinctrl_dev*pctldev){
	msm_pinctrl*p=pinctrl_get_drvdata(pctldev);
	return p&&p->soc->ngroups<=INT_MAX?(int)p->soc->ngroups:EINVAL;
}

const char*msm_get_group_name(pinctrl_dev*pctldev,unsigned selector){
	msm_pinctrl*p=pinctrl_get_drvdata(pctldev);
	return p&&selector<p->soc->ngroups?p->soc->groups[selector].grp.name:NULL;
}

int msm_get_group_pins(pinctrl_dev*pctldev,unsigned selector,const unsigned**pins,unsigned*num_pins){
	msm_pinctrl*p=pinctrl_get_drvdata(pctldev);
	const struct pingroup*group;
	if(unlikely(!p||!pins||!num_pins||selector>=p->soc->ngroups))return EINVAL;
	group=&p->soc->groups[selector].grp;
	if(group->npins>UINT_MAX)return EOVERFLOW;
	*pins=group->pins,*num_pins=(unsigned)group->npins;
	return 0;
}

int msm_get_functions_count(pinctrl_dev*pctldev){
	msm_pinctrl*p=pinctrl_get_drvdata(pctldev);
	return p&&p->soc->nfunctions<=INT_MAX?(int)p->soc->nfunctions:EINVAL;
}

const char*msm_get_function_name(pinctrl_dev*pctldev,unsigned selector){
	msm_pinctrl*p=pinctrl_get_drvdata(pctldev);
	return p&&selector<p->soc->nfunctions?p->soc->functions[selector].name:NULL;
}

int msm_get_function_groups(pinctrl_dev*pctldev,unsigned selector,const char*const**groups,unsigned*num_groups){
	msm_pinctrl*p=pinctrl_get_drvdata(pctldev);
	const struct pinfunction*function;
	if(unlikely(!p||!groups||!num_groups||selector>=p->soc->nfunctions))return EINVAL;
	function=&p->soc->functions[selector];
	if(function->flags&PINFUNCTION_FLAG_DERIVED){
		if(!p->derived_functions)return EINVAL;
		function=&p->derived_functions[selector];
	}
	if(function->ngroups>UINT_MAX)return EOVERFLOW;
	*groups=function->groups,*num_groups=(unsigned)function->ngroups;
	return 0;
}

int msm_pinctrl_set_mux(pinctrl_dev*pctldev,unsigned function,unsigned group){
	return msm_set_mux_selector(pinctrl_get_drvdata(pctldev),function,group);
}

int msm_pinctrl_gpio_request(pinctrl_dev*pctldev,unsigned pin){
	msm_pinctrl*p=pinctrl_get_drvdata(pctldev);
	const struct msm_pingroup*g;
	if(!msm_gpio_valid(p,pin))return EINVAL;
	g=&p->soc->groups[pin];
	if(!g->nfuncs)return 0;
	if(p->soc->gpio_func>=g->nfuncs)return EINVAL;
	return msm_set_mux_position(p,pin,p->soc->gpio_func);
}

int msm_pinctrl_gpio_direction(pinctrl_dev*pctldev,unsigned pin,bool input){
	msm_pinctrl*p=pinctrl_get_drvdata(pctldev);
	int r=msm_pinctrl_gpio_request(pctldev,pin);
	if(r)return r;
	if(input)return msm_gpio_direction_input_raw(p,pin);
	return 0;
}

int msm_pinctrl_pin_config(pinctrl_dev*pctldev,unsigned pin,enum pin_config_param param,uint32_t argument){
	msm_pinctrl*p=pinctrl_get_drvdata(pctldev);
	unsigned group;
	int r;
	if((r=msm_group_by_pin(p,pin,&group))!=0)return r;
	return msm_config_group(p,group,param,argument);
}

int msm_pinctrl_group_config(pinctrl_dev*pctldev,unsigned group,enum pin_config_param param,uint32_t argument){
	return msm_config_group(pinctrl_get_drvdata(pctldev),group,param,argument);
}

static int msm_parse_dt_config(of_node*node,msm_dt_config*config){
	uint32_t value;
	int biases=0,directions=0,count;
	if(unlikely(!node||!config))return EINVAL;
	*config=(msm_dt_config){.pull=-1,.drive=-1,.direction=-1};
	if(of_count_u8(node,"bias-disable")>=0)
		config->pull=MSM_NO_PULL,biases++;
	if(of_count_u8(node,"bias-pull-down")>=0)
		config->pull=MSM_PULL_DOWN,biases++;
	if(of_count_u8(node,"bias-bus-hold")>=0)
		config->pull=MSM_KEEPER,biases++;
	if(of_count_u8(node,"bias-pull-up")>=0)
		config->pull=MSM_PULL_UP,biases++;
	if(biases>1)return EINVAL;
	count=of_count_u32(node,"drive-strength");
	if(count>=0){
		if(count!=1||of_read_u32(node,"drive-strength",&value))return EINVAL;
		if(value>INT_MAX)return ERANGE;
		config->drive=(int)value;
	}else if(count!= -FDT_ERR_NOTFOUND)return EINVAL;
	if(of_count_u8(node,"input-enable")>=0)
		config->direction=0,directions++;
	if(of_count_u8(node,"output-disable")>=0)
		config->direction=1,directions++;
	if(of_count_u8(node,"output-enable")>=0)
		config->direction=2,directions++;
	if(of_count_u8(node,"output-low")>=0)
		config->direction=3,directions++;
	if(of_count_u8(node,"output-high")>=0)
		config->direction=4,directions++;
	return directions>1?EINVAL:0;
}

static int msm_validate_dt_group(msm_pinctrl*p,unsigned group,int function,const msm_dt_config*config){
	const struct msm_pingroup*g=&p->soc->groups[group];
	unsigned position;
	if(function>=0&&msm_mux_position(g,(unsigned)function,&position)!=0)return EINVAL;
	if(config->pull>=0){
		if(g->pull_bit<0)return ENOTSUP;
		if(config->pull==MSM_KEEPER&&p->soc->pull_no_keeper)return ENOTSUP;
	}
	if(config->drive>=0&&(g->drv_bit<0||config->drive<2||config->drive>16||(config->drive&1)))return EINVAL;
	if(config->direction==0||config->direction==1||config->direction==2)
		if(g->oe_bit<0)return ENOTSUP;
	if((config->direction==3||config->direction==4)&&g->out_bit<0)return ENOTSUP;
	return 0;
}

static int msm_apply_dt_group(msm_pinctrl*p,unsigned group,int function,const msm_dt_config*config){
	int r;
	if(function>=0&&(r=msm_set_mux_selector(p,(unsigned)function,group))!=0)return r;
	if(config->pull>=0){
		enum pin_config_param param=config->pull==MSM_NO_PULL?
			PIN_CONFIG_BIAS_DISABLE:config->pull==MSM_PULL_DOWN?
			PIN_CONFIG_BIAS_PULL_DOWN:config->pull==MSM_KEEPER?
			PIN_CONFIG_BIAS_BUS_HOLD:PIN_CONFIG_BIAS_PULL_UP;
		if((r=msm_config_group(p,group,param,1))!=0)return r;
	}
	if(config->drive>=0&&(r=msm_config_group(p,group,PIN_CONFIG_DRIVE_STRENGTH,(uint32_t)config->drive))!=0)return r;
	switch(config->direction){
		case 0:return msm_config_group(p,group,PIN_CONFIG_INPUT_ENABLE,1);
		case 1:return msm_config_group(p,group,PIN_CONFIG_OUTPUT_DISABLE,0);
		case 2:return msm_config_group(p,group,PIN_CONFIG_OUTPUT_ENABLE,1);
		case 3:return msm_config_group(p,group,PIN_CONFIG_OUTPUT,0);
		case 4:return msm_config_group(p,group,PIN_CONFIG_OUTPUT,1);
		default:return 0;
	}
}

int msm_apply_dt_leaf(msm_pinctrl*p,of_node*node){
	msm_dt_config config;
	unsigned*groups;
	unsigned function_selector;
	char*name,*function_name=NULL;
	int count,function=-1,r;
	count=of_count_string(node,"pins");
	if(count<0)return count== -FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(!count||count>INT_MAX/(int)sizeof(*groups))return EINVAL;
	if(!(groups=zalloc((size_t)count*sizeof(*groups))))return ENOMEM;
	if((r=msm_parse_dt_config(node,&config))!=0)goto out;
	function_name=of_read_string(node,"function",NULL);
	if(function_name){
		if((r=msm_function_by_name(p,function_name,&function_selector))!=0)goto out;
		if(function_selector>INT_MAX){
			r=EOVERFLOW;
			goto out;
		}
		function=(int)function_selector;
	}
	for(int i=0;i<count;i++){
		if(!(name=of_read_string_index(node,"pins",i,NULL))){
			r=EINVAL;
			goto out;
		}
		r=msm_group_by_name(p,name,&groups[i]);
		free(name);
		if(r||((r=msm_validate_dt_group(p,groups[i],function,&config))!=0))goto out;
	}
	for(int i=0;i<count;i++)if((r=msm_apply_dt_group(p,groups[i],function,&config))!=0)goto out;
	r=0;
out:
	free(function_name),free(groups);
	return r;
}

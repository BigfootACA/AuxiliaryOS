// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm Top Level Mode Multiplexer, adapted from Linux pinctrl-msm.c.
 */

#include"msm-pinctrl-private.h"

bool msm_reg_fits(const msm_pinctrl*p,const struct msm_pingroup*g,uint32_t reg){
	return p&&g&&g->tile<p->nbases&&p->bases[g->tile]&&
		p->sizes[g->tile]>=sizeof(uint32_t)&&
		(size_t)reg<=p->sizes[g->tile]-sizeof(uint32_t);
}

uint32_t msm_read(msm_pinctrl*p,const struct msm_pingroup*g,uint32_t reg){
	return mmio_read32(p->bases[g->tile]+reg);
}

void msm_write(msm_pinctrl*p,const struct msm_pingroup*g,uint32_t reg,uint32_t value){
	mmio_write32(p->bases[g->tile]+reg,value);
}

uint32_t msm_intr_target_reg(const struct msm_pingroup*g){
	return g->intr_target_reg?g->intr_target_reg:g->intr_cfg_reg;
}

bool msm_irq_capable(const struct msm_pingroup*g){
	return g&&(g->intr_detection_width==1||g->intr_detection_width==2)&&
		g->intr_enable_bit>=0&&g->intr_status_bit>=0&&
		g->intr_raw_status_bit>=0&&g->intr_polarity_bit>=0&&
		g->intr_detection_bit>=0;
}

bool msm_gpio_valid(msm_pinctrl*p,unsigned pin){
	return p&&pin<p->soc->ngpios&&!p->reserved[pin]&&
		pin<p->soc->ngroups;
}

int msm_build_derived_functions(msm_pinctrl*p){
	const struct msm_pinctrl_soc_data*soc;
	struct pinfunction*derived;
	bool needed=false;
	if(unlikely(!p||!(soc=p->soc)))return EINVAL;
	if(p->derived_functions)return 0;
	for(unsigned function=0;function<soc->nfunctions;function++)
		if(soc->functions[function].flags&PINFUNCTION_FLAG_DERIVED)needed=true;
	if(!needed)return 0;
	if(!(derived=zalloc(soc->nfunctions*sizeof(*derived))))return ENOMEM;
	for(unsigned function=0;function<soc->nfunctions;function++){
		const struct pinfunction*source=&soc->functions[function];
		const char**groups;
		size_t count=0;
		derived[function]=*source;
		if(!(source->flags&PINFUNCTION_FLAG_DERIVED))continue;
		derived[function].groups=NULL;
		derived[function].ngroups=0;
		for(unsigned group=0;group<soc->ngroups;group++){
			const struct msm_pingroup*pin=&soc->groups[group];
			for(unsigned position=0;position<pin->nfuncs;position++){
				if(pin->funcs[position]!=function)continue;
				count++;
				break;
			}
		}
		if(!count||!(groups=zalloc(count*sizeof(*groups)))){
			for(unsigned i=0;i<soc->nfunctions;i++)
				if(derived[i].flags&PINFUNCTION_FLAG_DERIVED)
					free((void*)derived[i].groups);
			free(derived);
			return count?ENOMEM:EINVAL;
		}
		count=0;
		for(unsigned group=0;group<soc->ngroups;group++){
			const struct msm_pingroup*pin=&soc->groups[group];
			for(unsigned position=0;position<pin->nfuncs;position++){
				if(pin->funcs[position]!=function)continue;
				groups[count++]=pin->grp.name;
				break;
			}
		}
		derived[function].groups=groups;
		derived[function].ngroups=count;
	}
	p->derived_functions=derived;
	return 0;
}

int msm_group_by_name(msm_pinctrl*p,const char*name,unsigned*out){
	if(unlikely(!p||!name||!out))return EINVAL;
	for(unsigned i=0;i<p->soc->ngroups;i++){
		const char*group=p->soc->groups[i].grp.name;
		if(group&&strcmp(group,name)==0){
			*out=i;
			return 0;
		}
	}
	return ENOENT;
}

int msm_group_by_pin(msm_pinctrl*p,unsigned pin,unsigned*out){
	if(unlikely(!p||!out||pin>=p->soc->npins))return EINVAL;
	if(pin<p->soc->ngroups){
		const struct pingroup*group=&p->soc->groups[pin].grp;
		if(group->npins==1&&group->pins&&group->pins[0]==pin){
			*out=pin;
			return 0;
		}
	}
	for(unsigned i=0;i<p->soc->ngroups;i++){
		const struct pingroup*group=&p->soc->groups[i].grp;
		for(size_t j=0;j<group->npins;j++)if(group->pins[j]==pin){
			*out=i;
			return 0;
		}
	}
	return ENOENT;
}

static int msm_function_by_prefix(msm_pinctrl*p,const char*name,size_t length,unsigned*out){
	for(unsigned i=0;i<p->soc->nfunctions;i++){
		const char*function=p->soc->functions[i].name;
		if(function&&strlen(function)==length&&strncmp(function,name,length)==0){
			*out=i;
			return 0;
		}
	}
	return ENOENT;
}

static bool msm_all_digits(const char*text){
	if(!*text)return false;
	while(*text>='0'&&*text<='9')text++;
	return !*text;
}

/*
 * Downstream trees name each lane, mirror and instance of a function on its
 * own (qup1_se7_l2, sdc4_clk_mira, cci_timer3), where the TLMM table has one
 * function at the same mux position. The mux is still checked against the
 * group the state names.
 */
int msm_function_by_name(msm_pinctrl*p,const char*name,unsigned*out){
	const char*suffix;
	size_t length;
	if(unlikely(!p||!name||!out))return EINVAL;
	length=strlen(name);
	if(!msm_function_by_prefix(p,name,length,out))return 0;
	for(unsigned i=0;i<p->soc->nfunction_aliases;i++)
		if(strcmp(p->soc->function_aliases[i].alias,name)==0)
			return msm_function_by_prefix(p,p->soc->function_aliases[i].function,strlen(p->soc->function_aliases[i].function),out);
	if((suffix=strrchr(name,'_'))){
		bool lane=suffix[1]=='l'&&msm_all_digits(suffix+2);
		bool mirror=strncmp(suffix+1,"mir",3)==0&&suffix[4]&&!suffix[5];
		if((lane||mirror)&&!msm_function_by_prefix(p,name,(size_t)(suffix-name),out))return 0;
	}
	while(length&&name[length-1]>='0'&&name[length-1]<='9')length--;
	if(length&&length<strlen(name))return msm_function_by_prefix(p,name,length,out);
	return ENOENT;
}

int msm_mux_position(const struct msm_pingroup*g,unsigned function,unsigned*position){
	if(unlikely(!g||!position||g->mux_bit<0||!g->funcs||!g->nfuncs))return ENOTSUP;
	for(unsigned i=0;i<g->nfuncs;i++)if(g->funcs[i]==function){
		*position=i;
		return 0;
	}
	return EINVAL;
}

unsigned msm_mux_mask(unsigned nfuncs){
	unsigned width=0,value=nfuncs?nfuncs-1U:0;
	while(value)width++,value>>=1;
	return width?((1U<<width)-1U):0;
}

void msm_ack_irq_locked(msm_pinctrl*p,const struct msm_pingroup*g){
	msm_write(p,g,g->intr_status_reg,g->intr_ack_high?BIT(g->intr_status_bit):0);
}

irq_data*msm_irq_data_for_pin(msm_pinctrl*p,unsigned pin){
	unsigned irq;
	if(!p||!p->domain)return NULL;
	irq=irq_find_mapping(p->domain,pin);
	return irq==IRQ_SPURIOUS?NULL:irq_get_data(irq);
}

static void msm_parent_enable(irq_data*data){
	if(data&&data->parent_data&&data->parent_data->chip&&data->parent_data->chip->enable)
		data->parent_data->chip->enable(data->parent_data);
}

static void msm_parent_disable(irq_data*data){
	if(data&&data->parent_data&&data->parent_data->chip&&data->parent_data->chip->disable)
		data->parent_data->chip->disable(data->parent_data);
}

static int msm_parent_set_type(irq_data*data,irq_type type){
	int r;
	if(!data||!data->parent_data||!data->parent_data->chip||!data->parent_data->chip->set_type)return ENOTSUP;
	r=data->parent_data->chip->set_type(data->parent_data,type);
	if(!r)data->parent_data->type=type;
	return r;
}

static void msm_update_direct_dual_edge(msm_pinctrl*p,irq_data*data){
	const struct msm_pingroup*g;
	irq_type type;
	unsigned pin;
	if(!p||!data||data->hwirq>=p->soc->ngpios)return;
	pin=(unsigned)data->hwirq,g=&p->soc->groups[pin];
	type=(msm_read(p,g,g->io_reg)&BIT(g->in_bit))?
		IRQ_TYPE_EDGE_FALLING:IRQ_TYPE_EDGE_RISING;
	(void)msm_parent_set_type(data,type);
}

static void msm_update_summary_dual_edge_locked(msm_pinctrl*p,const struct msm_pingroup*g){
	uint32_t before,after,config;
	unsigned tries=100;
	do{
		before=msm_read(p,g,g->io_reg)&BIT(g->in_bit);
		config=msm_read(p,g,g->intr_cfg_reg);
		if(before)config&=~BIT(g->intr_polarity_bit);
		else config|=BIT(g->intr_polarity_bit);
		msm_write(p,g,g->intr_cfg_reg,config);
		after=msm_read(p,g,g->io_reg)&BIT(g->in_bit);
		if(before==after)return;
	}while(tries--);
}

static void msm_summary_line_enable(msm_pinctrl*p,unsigned pin){
	const struct msm_pingroup*g=&p->soc->groups[pin];
	uint32_t value;
	uintn_t flags=spinlock_lock_irqsave(&p->lock);
	if(p->irq_summary_enabled[pin]){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return;
	}
	value=msm_read(p,g,g->intr_cfg_reg);
	value|=BIT(g->intr_raw_status_bit)|BIT(g->intr_enable_bit);
	msm_write(p,g,g->intr_cfg_reg,value);
	p->irq_summary_enabled[pin]=true;
	if(p->summary_users++==0&&p->summary_registered)irq_enable(p->summary_irq);
	spinlock_unlock_irqrestore(&p->lock,flags);
}

static void msm_summary_line_disable(msm_pinctrl*p,unsigned pin,irq_type type){
	const struct msm_pingroup*g=&p->soc->groups[pin];
	uint32_t value;
	uintn_t flags=spinlock_lock_irqsave(&p->lock);
	if(!p->irq_summary_enabled[pin]){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return;
	}
	value=msm_read(p,g,g->intr_cfg_reg);
	value&=~BIT(g->intr_enable_bit);
	if(type==IRQ_TYPE_LEVEL_LOW||type==IRQ_TYPE_LEVEL_HIGH)
		value&=~BIT(g->intr_raw_status_bit);
	msm_write(p,g,g->intr_cfg_reg,value);
	p->irq_summary_enabled[pin]=false;
	if(p->summary_users&&--p->summary_users==0&&p->summary_registered)irq_disable(p->summary_irq);
	spinlock_unlock_irqrestore(&p->lock,flags);
}

void msm_irq_enable_line(msm_pinctrl*p,irq_data*data){
	unsigned pin=(unsigned)data->hwirq;
	if(p->irq_direct[pin])msm_parent_enable(data);
	else msm_summary_line_enable(p,pin);
}

void msm_irq_disable_line(msm_pinctrl*p,irq_data*data){
	unsigned pin=(unsigned)data->hwirq;
	if(p->irq_direct[pin])msm_parent_disable(data);
	else msm_summary_line_disable(p,pin,data->type);
}

void msm_gpio_irq_enable(irq_data*data){
	msm_pinctrl*p=data?data->chip_data:NULL;
	unsigned pin;
	if(unlikely(!p||data->hwirq>=p->soc->ngpios))return;
	pin=(unsigned)data->hwirq,p->irq_active[pin]=true;
	if(!p->irq_masked_for_mux[pin])msm_irq_enable_line(p,data);
}

void msm_gpio_irq_disable(irq_data*data){
	msm_pinctrl*p=data?data->chip_data:NULL;
	unsigned pin;
	if(unlikely(!p||data->hwirq>=p->soc->ngpios))return;
	pin=(unsigned)data->hwirq,p->irq_active[pin]=false;
	if(!p->irq_masked_for_mux[pin])msm_irq_disable_line(p,data);
}

void msm_gpio_irq_eoi(irq_data*data,uint64_t token){
	msm_pinctrl*p=data?data->chip_data:NULL;
	const struct msm_pingroup*g;
	unsigned pin;
	uintn_t flags;
	if(unlikely(!p||data->hwirq>=p->soc->ngpios))return;
	pin=(unsigned)data->hwirq,g=&p->soc->groups[pin];
	if(p->irq_direct[pin]){
		if(p->irq_dual_edge[pin])msm_update_direct_dual_edge(p,data);
		if(data->parent_data&&data->parent_data->chip&&data->parent_data->chip->eoi)
			data->parent_data->chip->eoi(data->parent_data,token);
		return;
	}
	flags=spinlock_lock_irqsave(&p->lock);
	msm_ack_irq_locked(p,g);
	if(p->irq_dual_edge[pin])msm_update_summary_dual_edge_locked(p,g);
	spinlock_unlock_irqrestore(&p->lock,flags);
}

int msm_gpio_irq_set_type(irq_data*data,irq_type type){
	msm_pinctrl*p=data?data->chip_data:NULL;
	const struct msm_pingroup*g;
	uint32_t target,value,old,mask;
	unsigned pin,width;
	uintn_t flags;
	if(unlikely(!p||data->hwirq>=p->soc->ngpios))return EINVAL;
	pin=(unsigned)data->hwirq,g=&p->soc->groups[pin];
	if(!msm_irq_capable(g))return ENOTSUP;
	if(type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_EDGE_FALLING&&type!=IRQ_TYPE_EDGE_BOTH&&type!=IRQ_TYPE_LEVEL_HIGH&&type!=IRQ_TYPE_LEVEL_LOW)return EINVAL;
	if(p->irq_direct[pin]){
		p->irq_dual_edge[pin]=type==IRQ_TYPE_EDGE_BOTH&&
			p->soc->wakeirq_dual_edge_errata;
		if(p->irq_dual_edge[pin]){
			msm_update_direct_dual_edge(p,data);
			return 0;
		}
		return msm_parent_set_type(data,type);
	}
	flags=spinlock_lock_irqsave(&p->lock);
	width=g->intr_target_width?g->intr_target_width:3U;
	if(width>31U){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return EINVAL;
	}
	mask=(1U<<width)-1U;
	target=msm_read(p,g,msm_intr_target_reg(g));
	target&=~(mask<<g->intr_target_bit);
	target|=(g->intr_target_kpss_val&mask)<<g->intr_target_bit;
	msm_write(p,g,msm_intr_target_reg(g),target);
	old=value=msm_read(p,g,g->intr_cfg_reg);
	value|=BIT(g->intr_raw_status_bit);
	value&=~BIT(g->intr_polarity_bit);
	value&=~(((1U<<g->intr_detection_width)-1U)<<g->intr_detection_bit);
	p->irq_dual_edge[pin]=false;
	if(g->intr_detection_width==2){
		switch(type){
			case IRQ_TYPE_EDGE_RISING:
				value|=1U<<g->intr_detection_bit;
				value|=BIT(g->intr_polarity_bit);break;
			case IRQ_TYPE_EDGE_FALLING:
				value|=2U<<g->intr_detection_bit;
				value|=BIT(g->intr_polarity_bit);break;
			case IRQ_TYPE_EDGE_BOTH:
				value|=3U<<g->intr_detection_bit;
				value|=BIT(g->intr_polarity_bit);break;
			case IRQ_TYPE_LEVEL_HIGH:
				value|=BIT(g->intr_polarity_bit);break;
			default:break;
		}
	}else{
		if(type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_EDGE_FALLING||type==IRQ_TYPE_EDGE_BOTH)
			value|=BIT(g->intr_detection_bit);
		if(type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_LEVEL_HIGH)
			value|=BIT(g->intr_polarity_bit);
		if(type==IRQ_TYPE_EDGE_BOTH)p->irq_dual_edge[pin]=true;
	}
	msm_write(p,g,g->intr_cfg_reg,value);
	if(value!=old)msm_ack_irq_locked(p,g);
	if(p->irq_dual_edge[pin])msm_update_summary_dual_edge_locked(p,g);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

int msm_gpio_irq_set_affinity(irq_data*data,uint64_t cpu_mask){
	if(!data||!data->parent_data||!data->parent_data->chip||!data->parent_data->chip->set_affinity)return ENOTSUP;
	return data->parent_data->chip->set_affinity(data->parent_data,cpu_mask);
}

int msm_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	msm_pinctrl*p=domain?domain->host_data:NULL;
	if(unlikely(!p||!spec||!hwirq||!type||spec->param_count!=2||spec->param[0]>=p->soc->ngpios||p->reserved[spec->param[0]]))return EINVAL;
	if(!msm_irq_capable(&p->soc->groups[spec->param[0]]))return EINVAL;
	*hwirq=spec->param[0],*type=(irq_type)(spec->param[1]&0xfU);
	return 0;
}

const struct msm_gpio_wakeirq_map*msm_wake_map(msm_pinctrl*p,unsigned pin){
	for(unsigned i=0;i<p->soc->nwakeirq_map;i++)
		if(p->soc->wakeirq_map[i].gpio==pin)return &p->soc->wakeirq_map[i];
	return NULL;
}

int msm_wakeup_transfer_acquire(msm_pinctrl*p,unsigned pin){
	const struct msm_pingroup*g;
	uint32_t value;
	uintn_t flags;
	if(unlikely(!p||pin>=p->soc->ngpios))return EINVAL;
	g=&p->soc->groups[pin];
	if(!g->intr_wakeup_present_bit||!g->intr_wakeup_enable_bit)return 0;
	flags=spinlock_lock_irqsave(&p->lock);
	value=msm_read(p,g,g->intr_cfg_reg);
	if((value&BIT(g->intr_wakeup_present_bit))&&!(value&BIT(g->intr_wakeup_enable_bit))){
		msm_write(p,g,g->intr_cfg_reg,value|BIT(g->intr_wakeup_enable_bit));
		p->irq_wakeup_owned[pin]=true;
	}
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

void msm_wakeup_transfer_release(msm_pinctrl*p,unsigned pin){
	const struct msm_pingroup*g;
	uint32_t value;
	uintn_t flags;
	if(!p||pin>=p->soc->ngpios||!p->irq_wakeup_owned[pin])return;
	g=&p->soc->groups[pin];
	flags=spinlock_lock_irqsave(&p->lock);
	value=msm_read(p,g,g->intr_cfg_reg);
	msm_write(p,g,g->intr_cfg_reg,value&~BIT(g->intr_wakeup_enable_bit));
	p->irq_wakeup_owned[pin]=false;
	spinlock_unlock_irqrestore(&p->lock,flags);
}

int msm_gpio_direction_input_raw(msm_pinctrl*p,unsigned pin){
	const struct msm_pingroup*g;
	uint32_t value;
	uintn_t flags;
	if(!msm_gpio_valid(p,pin))return EINVAL;
	g=&p->soc->groups[pin];
	if(g->oe_bit<0)return ENOTSUP;
	flags=spinlock_lock_irqsave(&p->lock);
	value=msm_read(p,g,g->ctl_reg)&~BIT(g->oe_bit);
	msm_write(p,g,g->ctl_reg,value);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

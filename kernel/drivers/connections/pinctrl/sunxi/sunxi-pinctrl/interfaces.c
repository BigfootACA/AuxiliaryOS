/* SPDX-License-Identifier: GPL-2.0-only */
#include"sunxi-pinctrl.h"

static int sunxi_gpio_config(gpio_chip*chip,unsigned offset,unsigned flags){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	unsigned pin,shift,bank;
	uint32_t off,v,pull=0;
	uintn_t irqflags;
	if(!d||offset>=chip->ngpio||!sunxi_pin_valid(d,offset))return EINVAL;
	if(flags&GPIO_PULL_UP)pull=1;
	else if(flags&GPIO_PULL_DOWN)pull=2;
	bank=sunxi_bank(offset);
	pin=sunxi_pin(offset);
	off=bank*SUNXI_BANK_SIZE+SUNXI_PULL+(pin/16)*4;
	shift=2*(pin%16);
	irqflags=spinlock_lock_irqsave(&d->lock);
	v=sunxi_read(d,off);
	v=(v&~(3<<shift))|(pull<<shift);
	sunxi_write(d,off,v);
	spinlock_unlock_irqrestore(&d->lock,irqflags);
	return 0;
}

static int sunxi_gpio_xlate(gpio_chip*chip,const uint32_t*args,unsigned count,unsigned*offset,unsigned*flags){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	bool invalid=!d||!args||count<2||!offset||!flags;
	if(invalid)return EINVAL;
	if(args[0]>=d->banks||args[1]>=32||!sunxi_pin_valid(d,args[0]*32U+args[1]))return EINVAL;
	*offset=args[0]*32+args[1];
	*flags=count>2?args[2]:0;
	return 0;
}

const gpio_ops sunxi_gpio_ops={
	.request=sunxi_gpio_request,
	.free=sunxi_gpio_free,
	.get_direction=sunxi_gpio_direction,
	.direction_input=sunxi_gpio_input,
	.direction_output=sunxi_gpio_output,
	.get=sunxi_gpio_get,
	.set=sunxi_gpio_set,
	.set_config=sunxi_gpio_config,
	.of_xlate=sunxi_gpio_xlate,
};

static int sunxi_parse_pin(const struct sunxi_pinctrl_data*d,const char*name,unsigned*offset){
	unsigned bank,pin=0,i;
	if(!d||!d->soc||!name||!offset||name[0]!='P'||name[1]<'A'||name[1]>'Z')return EINVAL;
	bank=(unsigned)(name[1]-'A');
	if(bank<d->soc->base_bank||bank-d->soc->base_bank>=d->soc->banks)return EINVAL;
	bank-=d->soc->base_bank;
	i=2;
	if(!name[i])return EINVAL;
	for(;name[i]>='0'&&name[i]<='9';i++)pin=pin*10U+(unsigned)(name[i]-'0');
	if(name[i]||pin>=32)return EINVAL;
	*offset=bank*32+pin;
	return sunxi_pin_valid(d,*offset)?0:EINVAL;
}

static int sunxi_group_count(pinctrl_dev*p){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d?(int)d->group_count:EINVAL;
}

static const char*sunxi_group_name(pinctrl_dev*p,unsigned selector){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d&&selector<d->group_count?d->group_name_ptrs[selector]:NULL;
}

static int sunxi_group_pins(pinctrl_dev*p,unsigned selector,const unsigned**pins,unsigned*num){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	if(!d||selector>=d->group_count||!pins||!num)return EINVAL;
	*pins=d->group_pins[selector];
	*num=d->group_sizes[selector];
	return 0;
}

static int sunxi_function_count(pinctrl_dev*p){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d&&d->soc?(int)d->soc->function_count:EINVAL;
}
static const char*sunxi_function_name(pinctrl_dev*p,unsigned selector){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d&&d->soc&&selector<d->soc->function_count?
		d->soc->functions[selector]:NULL;
}
static int sunxi_function_groups(pinctrl_dev*p,unsigned selector,const char*const**groups,unsigned*num){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	if(!d||!d->soc||selector>=d->soc->function_count||!groups||!num)
		return EINVAL;
	*groups=d->group_name_ptrs,*num=d->group_count;
	return 0;
}

static int sunxi_set_mux(pinctrl_dev*p,unsigned function,unsigned group){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	unsigned mux[SUNXI_MAX_GROUP_PINS],i;
	const char*name;
	int r;
	if(!d||!d->soc||function>=d->soc->function_count||group>=d->group_count)return EINVAL;
	name=d->soc->functions[function];
	for(i=0;i<d->group_sizes[group];i++)
		if((r=sunxi_mux_lookup(d,d->group_pins[group][i],name,&mux[i]))!=0)
			return r;
	for(i=0;i<d->group_sizes[group];i++)
		if((r=sunxi_supply_enable(d,sunxi_bank(d->group_pins[group][i])))!=0)
			return r;
	for(i=0;i<d->group_sizes[group];i++)
		sunxi_mux_write(d,d->group_pins[group][i],mux[i]);
	return 0;
}

static int sunxi_pinctrl_gpio_request(pinctrl_dev*p,unsigned pin){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	if(!d||pin>=d->chip.ngpio||!sunxi_pin_valid(d,pin))return EINVAL;
	return sunxi_supply_enable(d,sunxi_bank(pin));
}

static int sunxi_pinctrl_gpio_direction(pinctrl_dev*p,unsigned pin,bool input){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	int r;
	if(!d||pin>=d->chip.ngpio||!sunxi_pin_valid(d,pin))return EINVAL;
	if((r=sunxi_supply_enable(d,sunxi_bank(pin)))!=0)return r;
	sunxi_mux_write(d,pin,input?0U:1U);
	return 0;
}

static int sunxi_pin_config(pinctrl_dev*p,unsigned pin,enum pin_config_param param,uint32_t argument){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	unsigned shift,bank;
	uint32_t off,v,pull=0;
	uintn_t flags;
	int r;
	if(!d||pin>=d->chip.ngpio||!sunxi_pin_valid(d,pin))return EINVAL;
	if((r=sunxi_supply_enable(d,sunxi_bank(pin)))!=0)return r;
	if(param==PIN_CONFIG_OUTPUT){
		sunxi_gpio_output(&d->chip,pin,!!argument);
		return 0;
	}
	if(param==PIN_CONFIG_INPUT_ENABLE){
		sunxi_gpio_input(&d->chip,pin);
		return 0;
	}
	if(param==PIN_CONFIG_OUTPUT_ENABLE){
		sunxi_mux_write(d,pin,1);
		return 0;
	}
	if(param==PIN_CONFIG_BIAS_PULL_UP)pull=1;
	else if(param==PIN_CONFIG_BIAS_PULL_DOWN)pull=2;
	else if(param==PIN_CONFIG_BIAS_DISABLE)pull=0;
	else if(param==PIN_CONFIG_DRIVE_STRENGTH){
		unsigned level;
		if(argument<10||argument>40||argument%10)return EINVAL;
		level=argument/10-1;
		bank=sunxi_bank(pin);
		shift=2*(sunxi_pin(pin)%16);
		off=bank*SUNXI_BANK_SIZE+SUNXI_DLEVEL+(sunxi_pin(pin)/16)*4;
		flags=spinlock_lock_irqsave(&d->lock);
		v=sunxi_read(d,off);
		v=(v&~(3<<shift))|(level<<shift);
		sunxi_write(d,off,v);
		spinlock_unlock_irqrestore(&d->lock,flags);
		return 0;
	}else return ENOTSUP;
	bank=sunxi_bank(pin);
	shift=2*(sunxi_pin(pin)%16);
	off=bank*SUNXI_BANK_SIZE+SUNXI_PULL+(sunxi_pin(pin)/16)*4;
	flags=spinlock_lock_irqsave(&d->lock);
	v=sunxi_read(d,off);
	v=(v&~(3<<shift))|(pull<<shift);
	sunxi_write(d,off,v);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

static int sunxi_dt_node_apply(pinctrl_dev*p,of_node*node){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	unsigned pins[SUNXI_MAX_GROUP_PINS],mux[SUNXI_MAX_GROUP_PINS];
	char*function;
	int count,i,r=0;
	if(!d||!node)return EINVAL;
	function=of_read_string(node,"function",NULL);
	if(!function)return EINVAL;
	count=of_count_string(node,"pins");
	if(count<=0||count>SUNXI_MAX_GROUP_PINS){
		free(function);
		return EINVAL;
	}
	for(i=0;i<count;i++){
		char*name=of_read_string_index(node,"pins",i,NULL);
		if(!name||(r=sunxi_parse_pin(d,name,&pins[i]))!=0){
			free(name);
			free(function);
			return r?:EINVAL;
		}
		free(name);
		if((r=sunxi_mux_lookup(d,pins[i],function,&mux[i]))!=0){
			free(function);
			return r;
		}
	}
	for(i=0;i<count;i++)if((r=sunxi_supply_enable(d,sunxi_bank(pins[i])))!=0){
		free(function);
		return r;
	}
	for(i=0;i<count;i++)sunxi_mux_write(d,pins[i],mux[i]);
	free(function);
	if(of_count_u8(node,"bias-disable")>=0)
		for(i=0;i<count&&!r;i++)
			r=sunxi_pin_config(p,pins[i],PIN_CONFIG_BIAS_DISABLE,0);
	if(!r&&of_count_u8(node,"bias-pull-up")>=0)
		for(i=0;i<count&&!r;i++)
			r=sunxi_pin_config(p,pins[i],PIN_CONFIG_BIAS_PULL_UP,1);
	if(!r&&of_count_u8(node,"bias-pull-down")>=0)
		for(i=0;i<count&&!r;i++)
			r=sunxi_pin_config(p,pins[i],PIN_CONFIG_BIAS_PULL_DOWN,1);
	if(!r){
		uint32_t strength;
		if(!of_read_u32(node,"drive-strength",&strength))
			for(i=0;i<count&&!r;i++)r=sunxi_pin_config(p,pins[i],PIN_CONFIG_DRIVE_STRENGTH,strength);
	}
	if(!r&&of_count_u8(node,"input-enable")>=0)
		for(i=0;i<count&&!r;i++)
			r=sunxi_pin_config(p,pins[i],PIN_CONFIG_INPUT_ENABLE,1);
	if(!r&&of_count_u8(node,"output-high")>=0)
		for(i=0;i<count&&!r;i++)
			r=sunxi_pin_config(p,pins[i],PIN_CONFIG_OUTPUT,1);
	if(!r&&of_count_u8(node,"output-low")>=0)
		for(i=0;i<count&&!r;i++)
			r=sunxi_pin_config(p,pins[i],PIN_CONFIG_OUTPUT,0);
	return r;
}

const pinctrl_ops sunxi_pinctrl_ops={
	.get_groups_count=sunxi_group_count,
	.get_group_name=sunxi_group_name,
	.get_group_pins=sunxi_group_pins,
	.get_functions_count=sunxi_function_count,
	.get_function_name=sunxi_function_name,
	.get_function_groups=sunxi_function_groups,
	.set_mux=sunxi_set_mux,
	.gpio_request_enable=sunxi_pinctrl_gpio_request,
	.gpio_set_direction=sunxi_pinctrl_gpio_direction,
	.pin_config_set=sunxi_pin_config,
	.dt_node_apply=sunxi_dt_node_apply,
};

int sunxi_parse_groups(struct sunxi_pinctrl_data*d,device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	int child;
	if(!tree)return ENODEV;
	child=fdt_first_subnode(tree,dev->of.node);
	while(child>=0){
		of_node node={.fdt=dev->of.fdt,.node=child};
		int count,i;
		char*group;
		if(d->group_count>=SUNXI_MAX_GROUPS)return EOVERFLOW;
		count=of_count_string(&node,"pins");
		if(count<=0){
			child=fdt_next_subnode(tree,child);
			continue;
		}
		if(count>SUNXI_MAX_GROUP_PINS)return EOVERFLOW;
		group=of_get_name(&node,NULL);
		if(!group)return ENOMEM;
		strlcpy(d->group_names[d->group_count],group,sizeof(d->group_names[0]));
		free(group);
		d->group_name_ptrs[d->group_count]=d->group_names[d->group_count];
		for(i=0;i<count;i++){
			char*pin_name=of_read_string_index(&node,"pins",i,&(size_t){0});
			unsigned offset;
			if(!pin_name||sunxi_parse_pin(d,pin_name,&offset)!=0){
				free(pin_name);
				return EINVAL;
			}
			d->group_pins[d->group_count][d->group_sizes[d->group_count]++]=offset;
			free(pin_name);
		}
		d->group_count++;
		child=fdt_next_subnode(tree,child);
	}
	return 0;
}

void sunxi_irq_disable(irq_data*data){
	struct sunxi_pinctrl_data*d=data?data->chip_data:NULL;
	uint64_t limit;
	unsigned bank,line,reg;
	uint32_t value;
	uintn_t flags;
	if(unlikely(!d||!d->soc))return;
	limit=(uint64_t)d->soc->irq_banks*SUNXI_IRQS_PER_BANK;
	if(data->hwirq>=limit)return;
	bank=(unsigned)data->hwirq/SUNXI_IRQS_PER_BANK;
	line=(unsigned)data->hwirq%SUNXI_IRQS_PER_BANK;
	reg=sunxi_irq_ctrl_reg(d,bank);
	flags=spinlock_lock_irqsave(&d->lock);
	value=sunxi_read(d,reg)&~BIT(line);
	sunxi_write(d,reg,value);
	spinlock_unlock_irqrestore(&d->lock,flags);
}

void sunxi_irq_enable(irq_data*data){
	struct sunxi_pinctrl_data*d=data?data->chip_data:NULL;
	const sunxi_irq_entry*entry;
	unsigned bank,line,reg;
	uint32_t value;
	uintn_t flags;
	if(unlikely(!d||data->hwirq>UINT_MAX))return;
	entry=sunxi_irq_by_hwirq(d,(unsigned)data->hwirq);
	if(!entry)return;
	bank=entry->bank;
	line=entry->line;
	reg=sunxi_irq_ctrl_reg(d,bank);
	flags=spinlock_lock_irqsave(&d->lock);
	sunxi_mux_write_locked(d,entry->pin,entry->mux);
	sunxi_write(d,sunxi_irq_status_reg(d,bank),BIT(line));
	value=sunxi_read(d,reg)|BIT(line);
	sunxi_write(d,reg,value);
	spinlock_unlock_irqrestore(&d->lock,flags);
}

void sunxi_irq_eoi(irq_data*data,uint64_t token){
	struct sunxi_pinctrl_data*d=data?data->chip_data:NULL;
	uint64_t limit;
	unsigned bank,line;
	(void)token;
	if(unlikely(!d||!d->soc))return;
	limit=(uint64_t)d->soc->irq_banks*SUNXI_IRQS_PER_BANK;
	if(data->hwirq>=limit)return;
	bank=(unsigned)data->hwirq/SUNXI_IRQS_PER_BANK;
	line=(unsigned)data->hwirq%SUNXI_IRQS_PER_BANK;
	sunxi_write(d,sunxi_irq_status_reg(d,bank),BIT(line));
}

int sunxi_irq_set_type(irq_data*data,irq_type type){
	struct sunxi_pinctrl_data*d=data?data->chip_data:NULL;
	const sunxi_irq_entry*entry;
	unsigned reg,shift,mode;
	uint32_t value;
	uintn_t flags;
	if(unlikely(!d||data->hwirq>UINT_MAX))return EINVAL;
	entry=sunxi_irq_by_hwirq(d,(unsigned)data->hwirq);
	if(!entry)return EINVAL;
	switch(type){
		case IRQ_TYPE_EDGE_RISING:mode=SUNXI_IRQ_EDGE_RISING;break;
		case IRQ_TYPE_EDGE_FALLING:mode=SUNXI_IRQ_EDGE_FALLING;break;
		case IRQ_TYPE_EDGE_BOTH:mode=SUNXI_IRQ_EDGE_BOTH;break;
		case IRQ_TYPE_LEVEL_HIGH:mode=SUNXI_IRQ_LEVEL_HIGH;break;
		case IRQ_TYPE_LEVEL_LOW:mode=SUNXI_IRQ_LEVEL_LOW;break;
		default:return EINVAL;
	}
	reg=sunxi_irq_cfg_reg(d,(unsigned)data->hwirq);
	shift=((unsigned)data->hwirq%8U)*4U;
	flags=spinlock_lock_irqsave(&d->lock);
	value=sunxi_read(d,reg);
	value=(value&~(0xfU<<shift))|(mode<<shift);
	sunxi_write(d,reg,value);
	spinlock_unlock_irqrestore(&d->lock,flags);
	(void)entry;
	return 0;
}

static int sunxi_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	struct sunxi_pinctrl_data*d=domain?domain->host_data:NULL;
	const sunxi_irq_entry*entry;
	unsigned pin;
	irq_type parsed;
	bool invalid=!d||!spec||!hwirq||!type;
	if(unlikely(invalid))return EINVAL;
	if(spec->param_count!=3||spec->param[0]>=d->banks||spec->param[1]>=32)return EINVAL;
	pin=spec->param[0]*32U+spec->param[1];
	if(!(entry=sunxi_irq_by_pin(d,pin)))return EINVAL;
	parsed=(irq_type)(spec->param[2]&0xfU);
	invalid=parsed!=IRQ_TYPE_NONE&&parsed!=IRQ_TYPE_EDGE_RISING&&parsed!=IRQ_TYPE_EDGE_FALLING;
	invalid=invalid&&parsed!=IRQ_TYPE_EDGE_BOTH&&parsed!=IRQ_TYPE_LEVEL_HIGH&&parsed!=IRQ_TYPE_LEVEL_LOW;
	if(invalid)return EINVAL;
	*hwirq=(uint64_t)entry->bank*SUNXI_IRQS_PER_BANK+entry->line;
	*type=parsed;
	return 0;
}

static int sunxi_irq_map(irq_domain*domain,irq_data*data){
	struct sunxi_pinctrl_data*d=domain?domain->host_data:NULL;
	const sunxi_irq_entry*entry;
	int r;
	if(unlikely(!d||!data||data->hwirq>UINT_MAX))return EINVAL;
	entry=sunxi_irq_by_hwirq(d,(unsigned)data->hwirq);
	if(!entry)return EINVAL;
	data->chip=&d->irqchip;
	data->chip_data=d;
	if((r=sunxi_supply_enable(d,sunxi_bank(entry->pin)))!=0)return r;
	if(data->type!=IRQ_TYPE_NONE&&(r=sunxi_irq_set_type(data,data->type))!=0)
		return r;
	sunxi_mux_write(d,entry->pin,entry->mux);
	return 0;
}

static void sunxi_irq_unmap(irq_domain*domain,irq_data*data){
	struct sunxi_pinctrl_data*d=domain?domain->host_data:NULL;
	const sunxi_irq_entry*entry;
	uintn_t flags;
	if(!d||!data||data->hwirq>UINT_MAX)return;
	sunxi_irq_disable(data);
	entry=sunxi_irq_by_hwirq(d,(unsigned)data->hwirq);
	if(!entry)return;
	flags=spinlock_lock_irqsave(&d->lock);
	if(sunxi_mux_read(d,entry->pin)==entry->mux)
		sunxi_mux_write_locked(d,entry->pin,0);
	spinlock_unlock_irqrestore(&d->lock,flags);
}

const irq_domain_ops sunxi_irq_domain_ops={
	.translate=sunxi_irq_translate,
	.map=sunxi_irq_map,
	.unmap=sunxi_irq_unmap,
};

bool sunxi_irq_cascade(unsigned irq,void*arg){
	sunxi_irq_parent*parent=arg;
	struct sunxi_pinctrl_data*d=parent?parent->controller:NULL;
	uint32_t pending;
	bool handled=false;
	(void)irq;
	if(unlikely(!d||!d->domain||parent->bank>=d->soc->irq_banks))return false;
	pending=sunxi_read(d,sunxi_irq_status_reg(d,parent->bank))&
		sunxi_read(d,sunxi_irq_ctrl_reg(d,parent->bank));
	while(pending){
		unsigned line=(unsigned)__builtin_ctz(pending);
		pending&=pending-1U;
		(void)irq_dispatch_domain(d->domain,(uint64_t)parent->bank*SUNXI_IRQS_PER_BANK+line,line);
		handled=true;
	}
	return handled||!(sunxi_read(d,sunxi_irq_status_reg(d,parent->bank))&
		sunxi_read(d,sunxi_irq_ctrl_reg(d,parent->bank)));
}

int sunxi_soc_validate(struct sunxi_pinctrl_data*d,uint64_t length){
	const sunxi_soc_data*s=d?d->soc:NULL;
	uint64_t required;
	unsigned max_hw_bank=0;
	bool flat,tabled;
	if(!s)return EINVAL;
	flat=s->mux&&s->mux_count;
	tabled=s->mux_tables&&s->mux_table_count;
	if(flat==tabled||!s->functions||!s->function_count||!s->valid)return EINVAL;
	if((s->mux||s->mux_count)&&!flat)return EINVAL;
	if((s->mux_tables||s->mux_table_count)&&!tabled)return EINVAL;
	if(tabled)for(size_t table=0;table<s->mux_table_count;table++)
		if(!s->mux_tables[table].entries||!s->mux_tables[table].count)return EINVAL;
	if(s->io_bias!=SUNXI_IO_BIAS_NONE&&s->io_bias!=SUNXI_IO_BIAS_POW_MODE_CTL)return EINVAL;
	if(s->io_bias==SUNXI_IO_BIAS_POW_MODE_CTL&&length<SUNXI_POW_MODE_CTL+sizeof(uint32_t))return ERANGE;
	if(!s->irq_banks)return s->irq_count?EINVAL:0;
	if(!s->irq||!s->irq_count||!s->irq_bank_map||s->irq_banks>SUNXI_MAX_IRQ_BANKS)return EINVAL;
	for(unsigned bank=0;bank<s->irq_banks;bank++)
		if(s->irq_bank_map[bank]>max_hw_bank)max_hw_bank=s->irq_bank_map[bank];
	required=SUNXI_IRQ_DEBOUNCE+(uint64_t)max_hw_bank*SUNXI_IRQ_BANK_SIZE+4U;
	if(length<required)return ERANGE;
	for(size_t i=0;i<s->irq_count;i++){
		const sunxi_irq_entry*entry=&s->irq[i];
		if(entry->bank>=s->irq_banks||entry->line>=SUNXI_IRQS_PER_BANK||entry->mux>0xf||!sunxi_pin_valid(d,entry->pin))return EINVAL;
		for(size_t j=0;j<i;j++)if(s->irq[j].pin==entry->pin||(s->irq[j].bank==entry->bank&&s->irq[j].line==entry->line))
			return EINVAL;
	}
	return 0;
}

int sunxi_irq_release(struct sunxi_pinctrl_data*d){
	int first=0,r;
	if(!d)return EINVAL;
	for(unsigned i=0;i<SUNXI_MAX_IRQ_BANKS;i++)if(d->irq_parent[i].registered){
		r=irq_unregister_handler(d->irq_parent[i].irq,sunxi_irq_cascade,&d->irq_parent[i]);
		if(r&&r!=ENOENT&&!first)first=r;
		if(!r||r==ENOENT)d->irq_parent[i].registered=false;
	}
	if(first)return first;
	if(d->domain){
		if((r=irq_domain_dispose_mappings(d->domain))!=0)return r;
		if((r=irq_domain_remove(d->domain))!=0)return r;
		d->domain=NULL;
	}
	return 0;
}

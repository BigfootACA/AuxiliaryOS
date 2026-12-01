/* SPDX-License-Identifier: GPL-2.0-only */
#include"qcom-lpass-lpi.h"

static int lpi_set_output(lpi_pinctrl*p,unsigned pin,bool value,bool enable){
	uint32_t config,io;
	uintn_t flags;
	if(unlikely(!p||pin>=p->variant->num_pins))return EINVAL;
	flags=spinlock_lock_irqsave(&p->lock);
	io=lpi_read(p,pin,LPI_GPIO_VALUE_REG);
	if(value)io|=LPI_GPIO_VALUE_OUT;
	else io&=~LPI_GPIO_VALUE_OUT;
	lpi_write(p,pin,LPI_GPIO_VALUE_REG,io);
	if(enable){
		config=lpi_read(p,pin,LPI_GPIO_CFG_REG)|LPI_GPIO_OE;
		lpi_write(p,pin,LPI_GPIO_CFG_REG,config);
	}
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int lpi_config_pin(lpi_pinctrl*p,unsigned pin,enum pin_config_param param,uint32_t argument){
	uint32_t config,encoded,mask=0;
	uintn_t flags;
	if(unlikely(!p||pin>=p->variant->num_pins))return EINVAL;
	if(param==PIN_CONFIG_SLEW_RATE)return lpi_config_slew(p,pin,argument);
	if(param==PIN_CONFIG_OUTPUT)return lpi_set_output(p,pin,!!argument,true);
	switch(param){
		case PIN_CONFIG_BIAS_DISABLE:encoded=0;mask=LPI_GPIO_PULL_MASK;break;
		case PIN_CONFIG_BIAS_PULL_DOWN:encoded=1;mask=LPI_GPIO_PULL_MASK;break;
		case PIN_CONFIG_BIAS_BUS_HOLD:encoded=2;mask=LPI_GPIO_PULL_MASK;break;
		case PIN_CONFIG_BIAS_PULL_UP:encoded=3;mask=LPI_GPIO_PULL_MASK;break;
		case PIN_CONFIG_DRIVE_STRENGTH:
			if(argument<2||argument>16||(argument&1U))return EINVAL;
			encoded=(argument/2U-1U)<<LPI_GPIO_STRENGTH_SHIFT;
			mask=LPI_GPIO_STRENGTH_MASK;
			break;
		case PIN_CONFIG_INPUT_ENABLE:
		case PIN_CONFIG_OUTPUT_DISABLE:encoded=0;mask=LPI_GPIO_OE;break;
		case PIN_CONFIG_OUTPUT_ENABLE:
			encoded=argument?LPI_GPIO_OE:0;mask=LPI_GPIO_OE;break;
		default:return ENOTSUP;
	}
	flags=spinlock_lock_irqsave(&p->lock);
	config=lpi_read(p,pin,LPI_GPIO_CFG_REG);
	config=(config&~mask)|(encoded&mask);
	lpi_write(p,pin,LPI_GPIO_CFG_REG,config);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int lpi_get_groups_count(pinctrl_dev*pctldev){
	lpi_pinctrl*p=pinctrl_get_drvdata(pctldev);
	return p&&p->variant->num_groups<=INT_MAX?(int)p->variant->num_groups:EINVAL;
}

static const char*lpi_get_group_name(pinctrl_dev*pctldev,unsigned selector){
	lpi_pinctrl*p=pinctrl_get_drvdata(pctldev);
	return p&&selector<p->variant->num_groups?p->variant->pins[p->variant->groups[selector].pin].name:NULL;
}

static int lpi_get_group_pins(pinctrl_dev*pctldev,unsigned selector,const unsigned**pins,unsigned*num_pins){
	lpi_pinctrl*p=pinctrl_get_drvdata(pctldev);
	if(unlikely(!p||!pins||!num_pins||selector>=p->variant->num_groups))return EINVAL;
	*pins=&p->variant->groups[selector].pin,*num_pins=1;
	return 0;
}

static int lpi_get_functions_count(pinctrl_dev*pctldev){
	lpi_pinctrl*p=pinctrl_get_drvdata(pctldev);
	return p&&p->variant->num_functions<=INT_MAX?(int)p->variant->num_functions:EINVAL;
}

static const char*lpi_get_function_name(pinctrl_dev*pctldev,unsigned selector){
	lpi_pinctrl*p=pinctrl_get_drvdata(pctldev);
	return p&&selector<p->variant->num_functions?p->variant->functions[selector].name:NULL;
}

static int lpi_get_function_groups(pinctrl_dev*pctldev,unsigned selector,const char*const**groups,unsigned*num_groups){
	lpi_pinctrl*p=pinctrl_get_drvdata(pctldev);
	if(unlikely(!p||!groups||!num_groups||selector>=p->variant->num_functions))return EINVAL;
	*groups=p->variant->functions[selector].groups;
	*num_groups=p->variant->functions[selector].num_groups;
	return 0;
}

static int lpi_pinctrl_set_mux(pinctrl_dev*pctldev,unsigned function,unsigned group){
	lpi_pinctrl*p=pinctrl_get_drvdata(pctldev);
	unsigned position;
	if(unlikely(!p||function>=p->variant->num_functions||!p->variant->functions[function].name||group>=p->variant->num_groups))return EINVAL;
	if(lpi_mux_position(&p->variant->groups[group],p->variant->functions[function].selector,&position)!=0)return EINVAL;
	return lpi_set_mux_position(p,group,position);
}

static int lpi_pinctrl_gpio_request(pinctrl_dev*pctldev,unsigned pin){
	return lpi_set_pin_mux_position(pinctrl_get_drvdata(pctldev),pin,0);
}

static int lpi_pinctrl_gpio_direction(pinctrl_dev*pctldev,unsigned pin,bool input){
	lpi_pinctrl*p=pinctrl_get_drvdata(pctldev);
	int r=lpi_set_pin_mux_position(p,pin,0);
	if(r)return r;
	if(input)return lpi_config_pin(p,pin,PIN_CONFIG_INPUT_ENABLE,1);
	return 0;
}

static int lpi_pinctrl_pin_config(pinctrl_dev*pctldev,unsigned pin,enum pin_config_param param,uint32_t argument){
	return lpi_config_pin(pinctrl_get_drvdata(pctldev),pin,param,argument);
}

static int lpi_pinctrl_group_config(pinctrl_dev*pctldev,unsigned group,enum pin_config_param param,uint32_t argument){
	lpi_pinctrl*p=pinctrl_get_drvdata(pctldev);
	if(unlikely(!p||group>=p->variant->num_groups))return EINVAL;
	return lpi_config_pin(p,p->variant->groups[group].pin,param,argument);
}

static int lpi_find_group(lpi_pinctrl*p,const char*name,unsigned*out){
	if(unlikely(!p||!name||!out))return EINVAL;
	for(unsigned i=0;i<p->variant->num_groups;i++)
		if(!strcmp(name,p->variant->pins[p->variant->groups[i].pin].name)){
			*out=i;
			return 0;
		}
	return ENOENT;
}

static int lpi_find_function(lpi_pinctrl*p,const char*name,unsigned*out){
	if(unlikely(!p||!name||!out))return EINVAL;
	for(unsigned i=0;i<p->variant->num_functions;i++)if(p->variant->functions[i].name&&!strcmp(name,p->variant->functions[i].name)){
		*out=i;
		return 0;
	}
	return ENOENT;
}

typedef struct lpi_dt_config{
	int pull;
	int drive;
	int slew;
	int direction;
}lpi_dt_config;

static int lpi_parse_dt_config(of_node*node,lpi_dt_config*config){
	uint32_t value;
	int biases=0,directions=0,count;
	if(unlikely(!node||!config))return EINVAL;
	*config=(lpi_dt_config){.pull=-1,.drive=-1,.slew=-1,.direction=-1};
	if(of_count_u8(node,"bias-disable")>=0)config->pull=0,biases++;
	if(of_count_u8(node,"bias-pull-down")>=0)config->pull=1,biases++;
	if(of_count_u8(node,"bias-bus-hold")>=0)config->pull=2,biases++;
	if(of_count_u8(node,"bias-pull-up")>=0)config->pull=3,biases++;
	if(biases>1)return EINVAL;
	count=of_count_u32(node,"drive-strength");
	if(count>=0){
		if(count!=1||of_read_u32(node,"drive-strength",&value)||value>INT_MAX)return EINVAL;
		config->drive=(int)value;
	}else if(count!= -FDT_ERR_NOTFOUND)return EINVAL;
	count=of_count_u32(node,"slew-rate");
	if(count>=0){
		if(count!=1||of_read_u32(node,"slew-rate",&value)||value>INT_MAX)return EINVAL;
		config->slew=(int)value;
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

static int lpi_validate_dt_pin(lpi_pinctrl*p,unsigned group,int function,const lpi_dt_config*config){
	unsigned position;
	if(unlikely(!p||!config||group>=p->variant->num_groups))return EINVAL;
	if(function>=0&&lpi_mux_position(&p->variant->groups[group],p->variant->functions[function].selector,&position)!=0)return EINVAL;
	if(config->drive>=0&&(config->drive<2||config->drive>16||(config->drive&1)))return EINVAL;
	if(config->slew>=0&&config->slew>LPI_SLEW_RATE_MAX)return EINVAL;
	return 0;
}

static int lpi_apply_dt_pin(lpi_pinctrl*p,unsigned group,int function,const lpi_dt_config*config){
	unsigned pin;
	int r;
	if(unlikely(!p||group>=p->variant->num_groups))return EINVAL;
	pin=p->variant->groups[group].pin;
	if(function>=0){
		unsigned position;
		(void)lpi_mux_position(&p->variant->groups[group],p->variant->functions[function].selector,&position);
		if((r=lpi_set_mux_position(p,group,position))!=0)return r;
	}
	if(config->pull>=0){
		enum pin_config_param param=config->pull==0?
			PIN_CONFIG_BIAS_DISABLE:config->pull==1?
			PIN_CONFIG_BIAS_PULL_DOWN:config->pull==2?
			PIN_CONFIG_BIAS_BUS_HOLD:PIN_CONFIG_BIAS_PULL_UP;
		if((r=lpi_config_pin(p,pin,param,1))!=0)return r;
	}
	if(config->drive>=0&&(r=lpi_config_pin(p,pin,PIN_CONFIG_DRIVE_STRENGTH,(uint32_t)config->drive))!=0)return r;
	if(config->slew>=0&&(r=lpi_config_slew(p,pin,(uint32_t)config->slew))!=0)return r;
	switch(config->direction){
		case 0:return lpi_config_pin(p,pin,PIN_CONFIG_INPUT_ENABLE,1);
		case 1:return lpi_config_pin(p,pin,PIN_CONFIG_OUTPUT_DISABLE,0);
		case 2:return lpi_config_pin(p,pin,PIN_CONFIG_OUTPUT_ENABLE,1);
		case 3:return lpi_config_pin(p,pin,PIN_CONFIG_OUTPUT,0);
		case 4:return lpi_config_pin(p,pin,PIN_CONFIG_OUTPUT,1);
		default:return 0;
	}
}

static int lpi_apply_dt_leaf(lpi_pinctrl*p,of_node*node){
	lpi_dt_config config;
	unsigned*groups,function_selector;
	char*name,*function_name=NULL;
	int count,function=-1,r;
	count=of_count_string(node,"pins");
	if(count<0)return count== -FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(!count||count>INT_MAX/(int)sizeof(*groups))return EINVAL;
	if(!(groups=zalloc((size_t)count*sizeof(*groups))))return ENOMEM;
	if((r=lpi_parse_dt_config(node,&config))!=0)goto out;
	function_name=of_read_string(node,"function",NULL);
	if(function_name){
		if((r=lpi_find_function(p,function_name,&function_selector))!=0)
			goto out;
		function=(int)function_selector;
	}
	for(int i=0;i<count;i++){
		if(!(name=of_read_string_index(node,"pins",i,NULL))){
			r=EINVAL;
			goto out;
		}
		r=lpi_find_group(p,name,&groups[i]);
		free(name);
		if(r||(r=lpi_validate_dt_pin(p,groups[i],function,&config))!=0)goto out;
	}
	for(int i=0;i<count;i++)if((r=lpi_apply_dt_pin(p,groups[i],function,&config))!=0)goto out;
	r=0;
out:
	free(function_name),free(groups);
	return r;
}

static int lpi_apply_dt_tree(lpi_pinctrl*p,of_node*node){
	fdt tree;
	bool applied=false;
	int child,r;
	if(unlikely(!p||!node||(tree=of_node_get_fdt(node))==NULL))return EINVAL;
	r=lpi_apply_dt_leaf(p,node);
	if(!r)applied=true;
	else if(r!=ENOENT)return r;
	for(
		child=fdt_first_subnode(tree,node->node);child>=0;
		child=fdt_next_subnode(tree,child)
	){
		of_node sub={.fdt=node->fdt,.node=child};
		r=lpi_apply_dt_tree(p,&sub);
		if(!r)applied=true;
		else if(r!=ENOENT)return r;
	}
	return applied?0:ENOENT;
}

static int lpi_pinctrl_dt_apply(pinctrl_dev*pctldev,of_node*node){
	return lpi_apply_dt_tree(pinctrl_get_drvdata(pctldev),node);
}

const pinctrl_ops lpi_pinctrl_ops={
	.get_groups_count=lpi_get_groups_count,
	.get_group_name=lpi_get_group_name,
	.get_group_pins=lpi_get_group_pins,
	.get_functions_count=lpi_get_functions_count,
	.get_function_name=lpi_get_function_name,
	.get_function_groups=lpi_get_function_groups,
	.set_mux=lpi_pinctrl_set_mux,
	.gpio_request_enable=lpi_pinctrl_gpio_request,
	.gpio_set_direction=lpi_pinctrl_gpio_direction,
	.pin_config_set=lpi_pinctrl_pin_config,
	.group_config_set=lpi_pinctrl_group_config,
	.dt_node_apply=lpi_pinctrl_dt_apply,
};

static int lpi_gpio_request(gpio_chip*chip,unsigned offset){
	return lpi_set_pin_mux_position(gpiochip_get_data(chip),offset,0);
}

static int lpi_gpio_get_direction(gpio_chip*chip,unsigned offset){
	lpi_pinctrl*p=gpiochip_get_data(chip);
	if(unlikely(!p||offset>=p->variant->num_pins))return EINVAL;
	return lpi_read(p,offset,LPI_GPIO_CFG_REG)&LPI_GPIO_OE?
		GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static int lpi_gpio_direction_input(gpio_chip*chip,unsigned offset){
	lpi_pinctrl*p=gpiochip_get_data(chip);
	int r=lpi_set_pin_mux_position(p,offset,0);
	if(r)return r;
	return lpi_config_pin(p,offset,PIN_CONFIG_INPUT_ENABLE,1);
}

static int lpi_gpio_direction_output(gpio_chip*chip,unsigned offset,bool value){
	lpi_pinctrl*p=gpiochip_get_data(chip);
	int r=lpi_set_pin_mux_position(p,offset,0);
	if(r)return r;
	return lpi_set_output(p,offset,value,true);
}

static int lpi_gpio_get(gpio_chip*chip,unsigned offset){
	lpi_pinctrl*p=gpiochip_get_data(chip);
	if(unlikely(!p||offset>=p->variant->num_pins))return EINVAL;
	return !!(lpi_read(p,offset,LPI_GPIO_VALUE_REG)&LPI_GPIO_VALUE_IN);
}

static int lpi_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	return lpi_set_output(gpiochip_get_data(chip),offset,value,false);
}

static int lpi_gpio_set_config(gpio_chip*chip,unsigned offset,unsigned flags){
	lpi_pinctrl*p=gpiochip_get_data(chip);
	unsigned bias=flags&(GPIO_PULL_UP|GPIO_PULL_DOWN|GPIO_BIAS_DISABLED);
	enum pin_config_param param;
	if(bias&&(bias&(bias-1U)))return EINVAL;
	if(!bias)return 0;
	param=bias&GPIO_PULL_UP?PIN_CONFIG_BIAS_PULL_UP:bias&GPIO_PULL_DOWN?PIN_CONFIG_BIAS_PULL_DOWN:PIN_CONFIG_BIAS_DISABLE;
	return lpi_config_pin(p,offset,param,1);
}

static int lpi_gpio_of_xlate(gpio_chip*chip,const uint32_t*args,unsigned count,unsigned*offset,unsigned*flags){
	lpi_pinctrl*p=gpiochip_get_data(chip);
	if(unlikely(!p||!args||!offset||!flags||count!=2||args[0]>=p->variant->num_pins))return EINVAL;
	*offset=args[0],*flags=args[1];
	return 0;
}

const gpio_ops lpi_gpio_ops={
	.request=lpi_gpio_request,
	.get_direction=lpi_gpio_get_direction,
	.direction_input=lpi_gpio_direction_input,
	.direction_output=lpi_gpio_direction_output,
	.get=lpi_gpio_get,
	.set=lpi_gpio_set,
	.set_config=lpi_gpio_set_config,
	.of_xlate=lpi_gpio_of_xlate,
};

int lpi_validate(lpi_pinctrl*p){
	bool seen[LPI_MAX_PINS]={false};
	if(
		unlikely(
			!p||!p->variant||!p->variant->pins||!p->variant->groups||!p->variant->functions||!p->variant->num_pins||
			p->variant->num_pins>LPI_MAX_PINS||p->variant->num_groups!=p->variant->num_pins||!p->variant->num_functions||
			(p->variant->flags&~(LPI_FLAG_SLEW_RATE_SAME_REG|LPI_FLAG_USE_PREDEFINED_PIN_OFFSET))
		)
	)return EINVAL;
	for(unsigned i=0;i<p->variant->num_pins;i++)if(
		p->variant->pins[i].number!=i||!p->variant->pins[i].name||!lpi_group_for_pin(p->variant,i,NULL)||!lpi_reg_fits(p,i,LPI_GPIO_VALUE_REG)
	)return ERANGE;
	for(unsigned i=0;i<p->variant->num_groups;i++){
		const lpi_group*group=&p->variant->groups[i];
		if(group->pin>=p->variant->num_pins||seen[group->pin])return EINVAL;
		seen[group->pin]=true;
		for(unsigned j=1;j<ARRAY_SIZE(group->functions);j++){
			unsigned selector=group->functions[j];
			bool found=selector==UINT_MAX;
			for(unsigned k=0;k<p->variant->num_functions&&!found;k++)
				found=p->variant->functions[k].name&&
					p->variant->functions[k].selector==selector;
			if(!found)return EINVAL;
		}
	}
	for(unsigned i=0;i<p->variant->num_functions;i++){
		const lpi_function*function=&p->variant->functions[i];
		if(!function->name)continue;
		if(!function->groups||!function->num_groups)return EINVAL;
		for(unsigned j=0;j<function->num_groups;j++){
			unsigned group,position;
			if(
				!function->groups[j]||lpi_find_group(p,function->groups[j],&group)||
				lpi_mux_position(&p->variant->groups[group],function->selector,&position)
			)return EINVAL;
		}
	}
	return 0;
}

void lpi_release(lpi_pinctrl*p){
	if(!p)return;
	if(p->gpio.registered)(void)gpiochip_remove(&p->gpio);
	if(p->pctldev){
		(void)pinctrl_unregister(p->pctldev);
		p->pctldev=NULL;
	}
	for(unsigned i=ARRAY_SIZE(p->clocks);i>0;i--){
		unsigned index=i-1;
		if(p->clock_enabled[index]){
			clk_disable_unprepare(p->clocks[index]);
			p->clock_enabled[index]=false;
		}
		if(p->clocks[index])clk_put(p->clocks[index]);
		p->clocks[index]=NULL;
	}
}

static bool lpi_clock_supplier_present(device*dev,const char*name){
	of_phandle_args args;
	of_match*match=NULL;
	fdt tree=of_node_get_fdt(&dev->of);
	if(!tree)return true;
	if(of_parse_phandle_with_args_by_name(
		&dev->of,"clocks","#clock-cells","clock-names",name,&args
	))return true;
	/* An unimplemented supplier would defer this pin controller forever. */
	return driver_find_by_node(tree,args.node.node,&match)!=NULL;
}

int lpi_get_clocks(lpi_pinctrl*p){
	static const char*const names[]={"core","audio"};
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(p->clocks);i++){
		errno=0,p->clocks[i]=clk_get_optional(p->dev,names[i]);
		if(!p->clocks[i]){
			if(errno==EPROBE_DEFER&&!lpi_clock_supplier_present(p->dev,names[i])){
				dev_debug(p->dev,"%s clock supplier is not implemented; continuing without the vote",names[i]);
				errno=0;
			}else if(errno)return errno;
			continue;
		}
		if((r=clk_prepare_enable(p->clocks[i]))!=0)return r;
		p->clock_enabled[i]=true;
	}
	return 0;
}

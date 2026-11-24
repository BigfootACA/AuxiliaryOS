/* SPDX-License-Identifier: GPL-2.0-only */
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"msm-pinctrl-private.h"

static int msm_apply_dt_tree(msm_pinctrl*p,of_node*node){
	fdt tree;
	bool applied=false;
	int child,r;
	if(unlikely(!p||!node||(tree=of_node_get_fdt(node))==NULL))return EINVAL;
	r=msm_apply_dt_leaf(p,node);
	if(r==0)applied=true;
	else if(r!=ENOENT)return r;
	for(
		child=fdt_first_subnode(tree,node->node);child>=0;
		child=fdt_next_subnode(tree,child)
	){
		of_node sub={.fdt=node->fdt,.node=child};
		r=msm_apply_dt_tree(p,&sub);
		if(r==0)applied=true;
		else if(r!=ENOENT)return r;
	}
	return applied?0:ENOENT;
}

static int msm_pinctrl_dt_apply(pinctrl_dev*pctldev,of_node*node){
	return msm_apply_dt_tree(pinctrl_get_drvdata(pctldev),node);
}

static const pinctrl_ops msm_pinctrl_ops={
	.get_groups_count=msm_get_groups_count,
	.get_group_name=msm_get_group_name,
	.get_group_pins=msm_get_group_pins,
	.get_functions_count=msm_get_functions_count,
	.get_function_name=msm_get_function_name,
	.get_function_groups=msm_get_function_groups,
	.set_mux=msm_pinctrl_set_mux,
	.gpio_request_enable=msm_pinctrl_gpio_request,
	.gpio_set_direction=msm_pinctrl_gpio_direction,
	.pin_config_set=msm_pinctrl_pin_config,
	.group_config_set=msm_pinctrl_group_config,
	.dt_node_apply=msm_pinctrl_dt_apply,
};

static int msm_gpio_request(gpio_chip*chip,unsigned offset){
	msm_pinctrl*p=gpiochip_get_data(chip);
	const struct msm_pingroup*g;
	if(!msm_gpio_valid(p,offset))return EINVAL;
	g=&p->soc->groups[offset];
	if(g->nfuncs)return msm_set_mux_position(p,offset,p->soc->gpio_func);
	return 0;
}

static int msm_gpio_get_direction(gpio_chip*chip,unsigned offset){
	msm_pinctrl*p=gpiochip_get_data(chip);
	const struct msm_pingroup*g;
	if(!msm_gpio_valid(p,offset))return EINVAL;
	g=&p->soc->groups[offset];
	if(g->oe_bit<0)return g->out_bit>=0?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
	dev_verbose(p->dev,"TLMM GPIO %u direction read at offset 0x%x",offset,g->ctl_reg);
	return msm_read(p,g,g->ctl_reg)&BIT(g->oe_bit)?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static int msm_gpio_direction_input(gpio_chip*chip,unsigned offset){
	msm_pinctrl*p=gpiochip_get_data(chip);
	int r=msm_gpio_request(chip,offset);
	if(r)return r;
	return msm_gpio_direction_input_raw(p,offset);
}

static int msm_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	msm_pinctrl*p=gpiochip_get_data(chip);
	if(!msm_gpio_valid(p,offset))return EINVAL;
	return msm_set_output(p,&p->soc->groups[offset],value,false);
}

static int msm_gpio_direction_output(gpio_chip*chip,unsigned offset,bool value){
	msm_pinctrl*p=gpiochip_get_data(chip);
	int r=msm_gpio_request(chip,offset);
	if(r)return r;
	return msm_set_output(p,&p->soc->groups[offset],value,true);
}

static int msm_gpio_get(gpio_chip*chip,unsigned offset){
	msm_pinctrl*p=gpiochip_get_data(chip);
	const struct msm_pingroup*g;
	int bit;
	if(!msm_gpio_valid(p,offset))return EINVAL;
	g=&p->soc->groups[offset];
	bit=g->in_bit>=0?g->in_bit:g->out_bit;
	if(bit<0)return ENOTSUP;
	return !!(msm_read(p,g,g->io_reg)&BIT(bit));
}

static int msm_gpio_set_config(gpio_chip*chip,unsigned offset,unsigned flags){
	msm_pinctrl*p=gpiochip_get_data(chip);
	unsigned bias=flags&(GPIO_PULL_UP|GPIO_PULL_DOWN|GPIO_BIAS_DISABLED);
	int r;
	if(!msm_gpio_valid(p,offset))return EINVAL;
	if(bias&&(bias&(bias-1U)))return EINVAL;
	if(bias){
		enum pin_config_param param=bias&GPIO_PULL_UP?PIN_CONFIG_BIAS_PULL_UP:bias&GPIO_PULL_DOWN?PIN_CONFIG_BIAS_PULL_DOWN:PIN_CONFIG_BIAS_DISABLE;
		if((r=msm_config_group(p,offset,param,1))!=0)return r;
	}
	if((flags&GPIO_OPEN_DRAIN)==GPIO_OPEN_DRAIN)return msm_config_group(p,offset,PIN_CONFIG_DRIVE_OPEN_DRAIN,1);
	if(flags&GPIO_OPEN_SOURCE)return ENOTSUP;
	return 0;
}

static int msm_gpio_of_xlate(gpio_chip*chip,const uint32_t*args,unsigned count,unsigned*offset,unsigned*flags){
	msm_pinctrl*p=gpiochip_get_data(chip);
	if(unlikely(!p||!args||!offset||!flags||count!=2||!msm_gpio_valid(p,args[0])))return EINVAL;
	*offset=args[0],*flags=args[1];
	return 0;
}

static const gpio_ops msm_gpio_ops={
	.request=msm_gpio_request,
	.get_direction=msm_gpio_get_direction,
	.direction_input=msm_gpio_direction_input,
	.direction_output=msm_gpio_direction_output,
	.get=msm_gpio_get,
	.set=msm_gpio_set,
	.set_config=msm_gpio_set_config,
	.of_xlate=msm_gpio_of_xlate,
};

static device_mem*msm_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static int msm_set_resource(msm_pinctrl*p,unsigned tile,device_mem*resource){
	if(unlikely(!p||!resource||tile>=MSM_TLMM_MAX_TILES))return EINVAL;
	if(resource->base>(uint64_t)(uintptr_t)-1||resource->length>SIZE_MAX||resource->length<sizeof(uint32_t))return ERANGE;
	p->bases[tile]=(uint8_t*)(uintptr_t)resource->base;
	p->sizes[tile]=(size_t)resource->length;
	return 0;
}

static int msm_configure_resources(msm_pinctrl*p){
	const struct msm_pinctrl_soc_data*soc;
	device_mem*resource;
	fdt tree;
	unsigned count=0,expected;
	int index,r;
	if(unlikely(!p||!p->dev||(soc=p->soc)==NULL))return EINVAL;
	if((!soc->tiles)!=(!soc->ntiles)||soc->ntiles>MSM_TLMM_MAX_TILES)return EINVAL;
	expected=soc->ntiles?:1U;
	for(resource=p->dev->res;resource;resource=resource->next)count++;
	if(!count)return ENODEV;
	if(!soc->ntiles){
		if((r=msm_set_resource(p,0,p->dev->res))!=0)return r;
		if(p->sizes[0]<=soc->reg_base)return ERANGE;
		p->bases[0]+=soc->reg_base;
		p->sizes[0]-=soc->reg_base;
		p->nbases=1;
		return 0;
	}
	if(!(tree=of_node_get_fdt(&p->dev->of)))return EINVAL;
	for(unsigned tile=0;tile<soc->ntiles;tile++){
		if(!soc->tiles[tile]||!*soc->tiles[tile])return ENODEV;
		index=fdt_stringlist_search(tree,p->dev->of.node,"reg-names",soc->tiles[tile]);
		if(index<0||(unsigned)index>=expected)return ENODEV;
		resource=msm_nth_resource(p->dev,(unsigned)index);
		if(!resource)return ENODEV;
		for(unsigned previous=0;previous<tile;previous++)
			if(p->bases[previous]&&p->bases[previous]==(uint8_t*)(uintptr_t)resource->base)return EINVAL;
		if((r=msm_set_resource(p,tile,resource))!=0)return r;
	}
	p->nbases=soc->ntiles;
	return 0;
}

static int msm_validate_soc(msm_pinctrl*p){
	const struct msm_pinctrl_soc_data*soc=p->soc;
	bool invalid;
	unsigned expected;
	if(!soc)return EINVAL;
	invalid=!soc->pins||!soc->groups||!soc->functions||!soc->npins||!soc->ngroups||!soc->nfunctions||!soc->ngpios;
	if(invalid)return EINVAL;
	if(soc->ngpios>MSM_TLMM_MAX_GPIOS||soc->ngpios>soc->ngroups)return EINVAL;
	expected=soc->ntiles?:1U;
	if((!soc->tiles)!=(!soc->ntiles)||soc->ntiles>MSM_TLMM_MAX_TILES||p->nbases!=expected)return EINVAL;
	for(unsigned tile=0;tile<soc->ntiles;tile++){
		if(!soc->tiles[tile]||!*soc->tiles[tile])return EINVAL;
		for(unsigned previous=0;previous<tile;previous++)
			if(strcmp(soc->tiles[previous],soc->tiles[tile])==0)return EINVAL;
	}
	for(unsigned i=0;i<soc->ngroups;i++){
		const struct msm_pingroup*g=&soc->groups[i];
		unsigned mux_width=0,mux_values;
		invalid=!g->grp.name||!g->grp.pins||!g->grp.npins||g->tile>=p->nbases;
		if(invalid)return EINVAL;
		for(size_t j=0;j<g->grp.npins;j++)if(g->grp.pins[j]>=soc->npins)
			return EINVAL;
		if(g->nfuncs){
			if(!g->funcs||g->mux_bit<0||g->mux_bit>=32||g->nfuncs>32U)return EINVAL;
			/* Linux TLMM tables use nfunctions as the trailing "_" placeholder for an unimplemented hardware mux slot. */
			for(unsigned function=0;function<g->nfuncs;function++)
				if(g->funcs[function]>soc->nfunctions)return EINVAL;
			mux_values=g->nfuncs-1U;
			while(mux_values)mux_width++,mux_values>>=1;
			if(mux_width&&mux_width>32U-(unsigned)g->mux_bit)return EINVAL;
		}else if(g->funcs)return EINVAL;
		invalid=(!g->egpio_enable)!=(!g->egpio_present)||g->egpio_enable<0||g->egpio_present<0||g->egpio_enable>=32||g->egpio_present>=32;
		if(invalid)return EINVAL;
		invalid=(!g->intr_wakeup_present_bit)!=(!g->intr_wakeup_enable_bit)||g->intr_wakeup_present_bit<0||g->intr_wakeup_enable_bit<0;
		if(invalid||g->intr_wakeup_present_bit>=32||g->intr_wakeup_enable_bit>=32)return EINVAL;
		if((g->mux_bit>=0||g->pull_bit>=0||g->drv_bit>=0||g->oe_bit>=0)&&!msm_reg_fits(p,g,g->ctl_reg))return ERANGE;
		if((g->in_bit>=0||g->out_bit>=0)&&!msm_reg_fits(p,g,g->io_reg))
			return ERANGE;
		if(msm_irq_capable(g)){
			unsigned width=g->intr_target_width?:3U;
			invalid=g->intr_target_bit<0||g->intr_target_bit>=32||width>32U||width>32U-(unsigned)g->intr_target_bit;
			if(invalid)return ERANGE;
			invalid=!msm_reg_fits(p,g,g->intr_cfg_reg)||!msm_reg_fits(p,g,g->intr_status_reg)||!msm_reg_fits(p,g,msm_intr_target_reg(g));
			if(invalid)return ERANGE;
		}
	}
	for(unsigned i=0;i<soc->nfunctions;i++){
		const struct pinfunction*function=&soc->functions[i];
		if(!function->name)return EINVAL;
		if(function->flags&PINFUNCTION_FLAG_DERIVED)continue;
		if(!function->groups||!function->ngroups)return EINVAL;
	}
	return 0;
}

static int msm_parse_reserved(msm_pinctrl*p){
	int count,r;
	count=of_count_u32(&p->dev->of,"gpio-reserved-ranges");
	if(count==-FDT_ERR_NOTFOUND)count=0;
	else if(count<0||count%2)return EINVAL;
	for(int i=0;i<count;i+=2){
		uint32_t first,length;
		if((r=of_read_u32_index(&p->dev->of,"gpio-reserved-ranges",i,&first)))return EINVAL;
		if((r=of_read_u32_index(&p->dev->of,"gpio-reserved-ranges",i+1,&length)))return EINVAL;
		if(first>=p->soc->ngpios||!length||length>p->soc->ngpios-first)return ERANGE;
		for(unsigned pin=first;pin<first+length;pin++)p->reserved[pin]=true;
	}
	/* The downstream binding lists reserved pins one by one. */
	count=of_count_u32(&p->dev->of,"qcom,gpios-reserved");
	if(count==-FDT_ERR_NOTFOUND)count=0;
	else if(count<0)return EINVAL;
	for(int i=0;i<count;i++){
		uint32_t pin;
		if((r=of_read_u32_index(&p->dev->of,"qcom,gpios-reserved",i,&pin)))return EINVAL;
		if(pin>=p->soc->ngpios)return ERANGE;
		p->reserved[pin]=true;
	}
	if(p->soc->reserved_gpios)for(unsigned i=0;p->soc->reserved_gpios[i]>=0;i++){
		unsigned pin=(unsigned)p->soc->reserved_gpios[i];
		if(pin>=p->soc->ngpios)return ERANGE;
		p->reserved[pin]=true;
	}
	return 0;
}

static int msm_find_wakeup_domain(msm_pinctrl*p){
	uint32_t phandle;
	of_node node;
	fdt tree;
	int count=of_count_u32(&p->dev->of,"wakeup-parent");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count!=1)return EINVAL;
	if(of_read_u32(&p->dev->of,"wakeup-parent",&phandle))return EINVAL;
	if(of_find_node_by_phandle(&p->dev->of,phandle,&node))return EINVAL;
	tree=of_node_get_fdt(&node);
	if(!(p->wakeup_domain=irq_domain_find(tree,node.node)))return EPROBE_DEFER;
	return 0;
}

static void msm_release(msm_pinctrl*p){
	if(!p)return;
	if(p->gpio.registered)(void)gpiochip_remove(&p->gpio);
	if(p->summary_registered){
		(void)irq_unregister_handler(p->summary_irq,msm_irq_cascade,p);
		p->summary_registered=false;
	}
	if(p->domain){
		(void)irq_domain_dispose_mappings(p->domain);
		(void)irq_domain_remove(p->domain);
		p->domain=NULL;
	}
	if(p->pctldev){
		(void)pinctrl_unregister(p->pctldev);
		p->pctldev=NULL;
	}
	if(p->derived_functions){
		for(unsigned i=0;i<p->soc->nfunctions;i++)
			if(p->derived_functions[i].flags&PINFUNCTION_FLAG_DERIVED)
				free((void*)p->derived_functions[i].groups);
		free(p->derived_functions);
		p->derived_functions=NULL;
	}
}

static int msm_pinctrl_probe(device*dev){
	msm_pinctrl*p;
	irq_data*parent_data;
	irq_type parent_type;
	const struct msm_pinctrl_soc_data*soc;
	int r;
	if(unlikely(!dev||!dev->data||!dev->of.match||!dev->res))return ENODEV;
	p=dev->data;
	soc=dev->of.match->data;
	if(unlikely(!soc))return ENODEV;
	memzero(p,sizeof(*p));
	p->dev=dev;
	p->soc=soc;
	spinlock_init(&p->lock);
	dev_verbose(
		dev,"TLMM profile: %u pins, %u GPIOs, %u groups, %u functions",
		soc->npins,soc->ngpios,soc->ngroups,soc->nfunctions
	);
	dev_verbose(dev,"TLMM configure resources begin");
	if((r=msm_configure_resources(p))!=0){
		dev_verbose(dev,"TLMM resources failed: %s",strerror(r));
		return r;
	}
	dev_verbose(dev,"TLMM configure resources complete: %u register bank(s)",p->nbases);
	dev_verbose(dev,"TLMM validate SoC data begin");
	if((r=msm_validate_soc(p))!=0){
		dev_verbose(dev,"TLMM SoC validation failed: %s",strerror(r));
		return r;
	}
	dev_verbose(dev,"TLMM validate SoC data complete");
	if((r=msm_build_derived_functions(p))!=0){
		dev_verbose(dev,"TLMM derived function groups failed: %s",strerror(r));
		goto fail;
	}
	dev_verbose(dev,"TLMM parse reserved GPIOs begin");
	if((r=msm_parse_reserved(p))!=0){
		dev_verbose(dev,"TLMM reserved GPIO parsing failed: %s",strerror(r));
		return r;
	}
	dev_verbose(dev,"TLMM parse reserved GPIOs complete");
	dev_verbose(dev,"TLMM resolve summary interrupt begin");
	r=of_irq_get(&dev->of,0,&p->summary_irq,&parent_type);
	if(r==ENOENT||r==ENODEV||r==EPROBE_DEFER){
		p->summary_irq=IRQ_SPURIOUS;
		parent_type=IRQ_TYPE_NONE;
	}else if(r!=0)return r;
	if(p->summary_irq!=IRQ_SPURIOUS){
		parent_data=irq_get_data(p->summary_irq);
		if(!parent_data||!(p->summary_parent_domain=parent_data->domain)){
			p->summary_irq=IRQ_SPURIOUS;
			parent_type=IRQ_TYPE_NONE;
		}
	}
	dev_verbose(dev,"TLMM summary interrupt resolved: IRQ %u type %u",p->summary_irq,(unsigned)parent_type);
	dev_verbose(dev,"TLMM resolve wakeup domain begin");
	if((r=msm_find_wakeup_domain(p))!=0)return r;
	dev_verbose(dev,"TLMM resolve wakeup domain complete");
	p->desc=(pinctrl_desc){
		.name=dev->id,
		.pins=soc->pins,
		.npins=soc->npins,
		.ops=&msm_pinctrl_ops,
	};
	dev_verbose(dev,"TLMM register pinctrl provider begin");
	if(!(p->pctldev=pinctrl_register(&p->desc,dev,p))){
		r=errno?:ENOMEM;
		goto fail;
	}
	dev_verbose(dev,"TLMM register pinctrl provider complete");
	p->irqchip=(irq_chip){
		.name="qcom-msm-gpio",
		.data=p,
		.enable=msm_gpio_irq_enable,
		.disable=msm_gpio_irq_disable,
		.eoi=msm_gpio_irq_eoi,
		.set_type=msm_gpio_irq_set_type,
		.set_affinity=msm_gpio_irq_set_affinity,
	};
	dev_verbose(dev,"TLMM create GPIO interrupt domain begin");
	p->domain=irq_domain_create(
		"qcom-msm-gpio",of_node_get_fdt(&dev->of),
		dev->of.node,soc->ngpios,&p->irqchip,&msm_irq_domain_ops,p,
		p->wakeup_domain?p->wakeup_domain:p->summary_parent_domain,0
	);
	if(!p->domain){
		r=errno?:ENOMEM;
		goto fail;
	}
	dev_verbose(dev,"TLMM create GPIO interrupt domain complete");
	if(p->summary_irq!=IRQ_SPURIOUS){
		dev_verbose(dev,"TLMM register summary handler begin");
		if((r=irq_register(p->summary_irq,msm_irq_cascade,p,"qcom-msm-gpio"))!=0)goto fail;
		p->summary_registered=true;
		dev_verbose(dev,"TLMM configure summary interrupt type begin");
		if(parent_type!=IRQ_TYPE_NONE&&(r=irq_set_type(p->summary_irq,parent_type))!=0)goto fail;
		dev_verbose(dev,"TLMM configure summary interrupt type complete");
	}
	dev_verbose(dev,"TLMM register summary handler complete");
	p->gpio=(gpio_chip){
		.label=dev->id,
		.dev=dev,
		.ops=&msm_gpio_ops,
		.driver_data=p,
		.ngpio=soc->ngpios,
		.base=-1,
	};
	dev_verbose(dev,"TLMM register GPIO provider begin");
	if((r=gpiochip_add(&p->gpio))!=0)goto fail;
	dev_verbose(dev,"TLMM register GPIO provider complete");
	dev_info(dev,"Qualcomm TLMM: %u pins, %u GPIOs, %u functions",soc->npins,soc->ngpios,soc->nfunctions);
	return 0;
fail:
	msm_release(p);
	return r;
}

#endif
static const of_match msm_pinctrl_of_match[]={
	OF_MATCH("qcom,msm8916-pinctrl",&qcom_msm8916_pinctrl),
	OF_MATCH("qcom,msm8998-pinctrl",&qcom_msm8998_pinctrl),
	OF_MATCH("qcom,sdm660-pinctrl",&qcom_sdm660_pinctrl),
	OF_MATCH("qcom,sdm630-pinctrl",&qcom_sdm660_pinctrl),
	OF_MATCH("qcom,sdm845-pinctrl",&qcom_sdm845_pinctrl),
	OF_MATCH("qcom,sdm845-pinctrl-v2",&qcom_sdm845_v2_pinctrl),
	OF_MATCH("qcom,sc7280-pinctrl",&qcom_sc7280_pinctrl),
	OF_MATCH("qcom,sc8280xp-tlmm",&qcom_sc8280xp_pinctrl),
	OF_MATCH("qcom,sc8180x-tlmm",&qcom_sc8180x_pinctrl),
	OF_MATCH("qcom,x1e80100-tlmm",&qcom_x1e80100_pinctrl),
	OF_MATCH("qcom,glymur-tlmm",&qcom_glymur_pinctrl),
	OF_MATCH("qcom,mahua-tlmm",&qcom_mahua_pinctrl),
	OF_MATCH("qcom,milos-tlmm",&qcom_milos_pinctrl),
	OF_MATCH("qcom,eliza-tlmm",&qcom_eliza_pinctrl),
	OF_MATCH("qcom,kera-tlmm",&qcom_eliza_downstream_pinctrl),
	OF_MATCH("qcom,maili-tlmm",&qcom_maili_pinctrl),
	OF_MATCH("qcom,hawi-tlmm",&qcom_hawi_pinctrl),
	OF_MATCH("qcom,sm8250-pinctrl",&qcom_sm8250_pinctrl),
	OF_MATCH("qcom,sm8150-pinctrl",&qcom_sm8150_pinctrl),
	OF_MATCH("qcom,sm8350-tlmm",&qcom_sm8350_pinctrl),
	OF_MATCH("qcom,sm8450-tlmm",&qcom_sm8450_pinctrl),
	OF_MATCH("qcom,sm8550-tlmm",&qcom_sm8550_pinctrl),
	OF_MATCH("qcom,kalama-pinctrl",&qcom_sm8550_downstream_pinctrl),
	OF_MATCH("qcom,kalama-pinctrl-v2",&qcom_sm8550_downstream_pinctrl_v2),
	OF_MATCH("qcom,sm8650-tlmm",&qcom_sm8650_pinctrl),
	OF_MATCH("qcom,pineapple-pinctrl",&qcom_sm8650_downstream_pinctrl),
	OF_MATCH("qcom,sm8750-tlmm",&qcom_sm8750_pinctrl),
	OF_MATCH("qcom,sun-tlmm",&qcom_sm8750_downstream_pinctrl),
	OF_MATCH("qcom,kaanapali-tlmm",&qcom_kaanapali_pinctrl),
	OF_MATCH("qcom,canoe-tlmm",&qcom_canoe_pinctrl),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_gpio_acpi,msm_pinctrl_of_match,false);
#else
extern const struct driver_acpi_ops qcom_gpio_acpi;

static driver msm_pinctrl_driver={
	.acpi=&qcom_gpio_acpi,
	.id="qcom-msm-pinctrl",
	.name="Qualcomm MSM TLMM pinctrl/GPIO",
	.type=DRIVER_PINCTRL,
	.data_size=sizeof(msm_pinctrl),
	.probe=msm_pinctrl_probe,
	.of=(of_match*)msm_pinctrl_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(msm_pinctrl_driver);
#endif

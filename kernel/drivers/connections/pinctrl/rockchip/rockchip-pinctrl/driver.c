/* SPDX-License-Identifier: GPL-2.0-only */
#include"rockchip-pinctrl.h"
#include"../rockchip-pinctrl-data.h"

static int rk_gpio_for_bank(struct rockchip_pinctrl*info,struct rockchip_pin_bank*bank,gpio_chip**out){
	fdt tree;
	int child,fallback=-1;
	unsigned ordinal=0;
	if(!info||!bank||!out||(tree=of_node_get_fdt(&info->dev->of))==NULL)
		return EINVAL;
	child=fdt_first_subnode(tree,info->dev->of.node);
	while(child>=0){
		of_node node={.fdt=info->dev->of.fdt,.node=child};
		uint32_t first,count;
		if(fdt_getprop(tree,child,"gpio-controller",NULL)){
			if(!of_read_u32_index(&node,"gpio-ranges",2,&first)&&!of_read_u32_index(&node,"gpio-ranges",3,&count)&&bank->pin_base==first&&count>=bank->nr_pins){
				fallback=child;
				break;
			}
			if(ordinal++==bank->bank_num)fallback=child;
		}
		child=fdt_next_subnode(tree,child);
	}
	if(fallback<0)return ENODEV;
	{
		device*gpio_dev=device_find_by_node(tree,fallback);
		gpio_chip*chip;
		if(!gpio_dev||gpio_dev->status!=DEVICE_STARTED)return EPROBE_DEFER;
		chip=gpiochip_find_by_device(gpio_dev);
		if(!chip)return errno?:EPROBE_DEFER;
		*out=chip;
	}
	return 0;
}

static int rk_set_gpio_direction(struct rockchip_pin_bank*bank,unsigned pin,bool input,bool value,bool preserve){
	gpio_chip*chip;
	int r;
	if((r=rk_set_mux(bank,pin,0))!=0)return r;
	if((r=rk_gpio_for_bank(bank->drvdata,bank,&chip))!=0)return r;
	if(pin>=chip->ngpio)return EINVAL;
	if(input)return chip->ops->direction_input(chip,pin);
	if(preserve){
		r=chip->ops->get(chip,pin);
		if(r<0)return EIO;
		value=!!r;
	}
	return chip->ops->direction_output(chip,pin,value);
}

static bool rk_known_config_property(const char*name){
	static const char*const properties[]={
		"phandle","linux,phandle","status",
		"bias-disable","bias-pull-up","bias-pull-down",
		"bias-bus-hold","bias-pull-pin-default","drive-strength",
		"input-schmitt-enable","input-schmitt-disable","input-enable",
		"output-enable","output-high","output-low",
	};
	unsigned i;
	for(i=0;i<ARRAY_SIZE(properties);i++)
		if(strcmp(name,properties[i])==0)return true;
	return false;
}

static int rk_config_flags(of_node*node,unsigned*pull,uint32_t*drive,int*schmitt,int*direction){
	fdt tree;
	int property,biases=0,outputs=0;
	const char*name;
	uint32_t value;
	if(!node||!pull||!drive||!schmitt||!direction||!(tree=of_node_get_fdt(node)))return EINVAL;
	*pull=UINT_MAX,*drive=UINT32_MAX,*schmitt=-1,*direction=-1;
	for(property=fdt_first_property_offset(tree,node->node);property>=0;property=fdt_next_property_offset(tree,property)){
		if(!fdt_getprop_by_offset(tree,property,&name,NULL)||!name)return EINVAL;
		if(!rk_known_config_property(name))return ENOTSUP;
	}
	if(of_count_u8(node,"bias-disable")>=0)
		*pull=RK_PULL_DISABLE,biases++;
	if(of_count_u8(node,"bias-pull-up")>=0)*pull=RK_PULL_UP,biases++;
	if(of_count_u8(node,"bias-pull-down")>=0)*pull=RK_PULL_DOWN,biases++;
	if(of_count_u8(node,"bias-bus-hold")>=0)*pull=RK_PULL_BUS_HOLD,biases++;
	if(of_count_u8(node,"bias-pull-pin-default")>=0)
		*pull=RK_PULL_PIN_DEFAULT,biases++;
	if(biases>1)return EINVAL;
	property=of_count_u32(node,"drive-strength");
	if(property>=0){
		if(property!=1||of_read_u32(node,"drive-strength",&value))return EINVAL;
		*drive=value;
	}else if(property!= -FDT_ERR_NOTFOUND)return EINVAL;
	if(of_count_u8(node,"input-schmitt-enable")>=0)*schmitt=1;
	if(of_count_u8(node,"input-schmitt-disable")>=0){
		if(*schmitt>=0)return EINVAL;
		*schmitt=0;
	}
	if(of_count_u8(node,"input-enable")>=0)*direction=0,outputs++;
	if(of_count_u8(node,"output-enable")>=0)*direction=3,outputs++;
	if(of_count_u8(node,"output-low")>=0)*direction=1,outputs++;
	if(of_count_u8(node,"output-high")>=0)*direction=2,outputs++;
	return outputs>1?EINVAL:0;
}

static int rk_validate_config(struct rockchip_pin_bank*bank,unsigned pin,of_node*config){
	unsigned pull;
	uint32_t drive;
	int schmitt,direction,r;
	if((r=rk_config_flags(config,&pull,&drive,&schmitt,&direction))!=0)return r;
	if(pull!=UINT_MAX&&!rk_pull_supported(bank->drvdata->ctrl,(enum rk_pull_config)pull))return ENOTSUP;
	if(drive!=UINT32_MAX){
		if(!bank->drvdata->ctrl->drv_calc_reg)return ENOTSUP;
		if(!rk_drive_argument_valid(bank,pin,drive))return EINVAL;
	}
	if(schmitt>=0&&!bank->drvdata->ctrl->schmitt_calc_reg)return ENOTSUP;
	if(direction>=0){
		gpio_chip*chip;
		if((r=rk_gpio_for_bank(bank->drvdata,bank,&chip))!=0)return r;
		if(pin>=chip->ngpio)return EINVAL;
	}
	return 0;
}

static int rk_apply_config(struct rockchip_pin_bank*bank,unsigned pin,of_node*config){
	unsigned pull;
	uint32_t drive;
	int schmitt,direction,r;
	if((r=rk_config_flags(config,&pull,&drive,&schmitt,&direction))!=0)return r;
	if(pull!=UINT_MAX&&(r=rk_set_pull(bank,pin,(enum rk_pull_config)pull))!=0)
		return r;
	if(drive!=UINT32_MAX&&(r=rk_set_drive(bank,pin,drive))!=0)return r;
	if(schmitt>=0&&(r=rk_set_schmitt(bank,pin,!!schmitt))!=0)return r;
	switch(direction){
		case 0:return rk_set_gpio_direction(bank,pin,true,false,false);
		case 1:return rk_set_gpio_direction(bank,pin,false,false,false);
		case 2:return rk_set_gpio_direction(bank,pin,false,true,false);
		case 3:return rk_set_gpio_direction(bank,pin,false,false,true);
		default:return 0;
	}
}

static int rk_apply_state_node(struct rockchip_pinctrl*info,of_node*node){
	int count,i,r,child;
	fdt tree;
	bool applied=false;
	count=of_count_u32(node,"rockchip,pins");
	if(count>=0){
		if(!count||count%4)return EINVAL;
		for(i=0;i<count;i+=4){
			uint32_t bank_num,pin,mux,phandle;
			struct rockchip_pin_bank*bank;
			of_node config;
			if(
				of_read_u32_index(node,"rockchip,pins",i,&bank_num)||
				of_read_u32_index(node,"rockchip,pins",i+1,&pin)||
				of_read_u32_index(node,"rockchip,pins",i+2,&mux)||
				of_read_u32_index(node,"rockchip,pins",i+3,&phandle)
			)return EINVAL;
			if(!(bank=rk_bank_by_num(info,bank_num))||pin>=bank->nr_pins)
				return EINVAL;
			if((r=rk_validate_mux(bank,pin,mux))!=0)return r;
			if((r=of_find_node_by_phandle(node,phandle,&config))!=0)return r;
			if((r=rk_validate_config(bank,pin,&config))!=0)return r;
		}
		for(i=0;i<count;i+=4){
			uint32_t bank_num,pin,mux,phandle;
			struct rockchip_pin_bank*bank;
			of_node config;
			if(
				of_read_u32_index(node,"rockchip,pins",i,&bank_num)||
				of_read_u32_index(node,"rockchip,pins",i+1,&pin)||
				of_read_u32_index(node,"rockchip,pins",i+2,&mux)||
				of_read_u32_index(node,"rockchip,pins",i+3,&phandle)
			)return EINVAL;
			bank=rk_bank_by_num(info,bank_num);
			of_find_node_by_phandle(node,phandle,&config);
			if((r=rk_set_mux(bank,pin,mux))!=0)return r;
			if((r=rk_apply_config(bank,pin,&config))!=0)return r;
		}
		applied=true;
	}else if(count!= -FDT_ERR_NOTFOUND)return EINVAL;
	if(!(tree=of_node_get_fdt(node)))return EINVAL;
	for(child=fdt_first_subnode(tree,node->node);child>=0;child=fdt_next_subnode(tree,child)){
		of_node sub={.fdt=node->fdt,.node=child};
		r=rk_apply_state_node(info,&sub);
		if(r==ENOENT)continue;
		if(r)return r;
		applied=true;
	}
	return applied?0:ENOENT;
}

static int rk_dt_node_apply(pinctrl_dev*pctldev,of_node*node){
	struct rockchip_pinctrl*info=pinctrl_get_drvdata(pctldev);
	if(info&&node)return rk_apply_state_node(info,node);
	return EINVAL;
}

static int rk_pin_config_set(pinctrl_dev*pctldev,unsigned pin,enum pin_config_param param,uint32_t argument){
	struct rockchip_pinctrl*info=pinctrl_get_drvdata(pctldev);
	struct rockchip_pin_bank*bank=rk_bank_by_pin(info,pin);
	unsigned local;
	if(!bank)return EINVAL;
	local=pin-bank->pin_base;
	switch(param){
		case PIN_CONFIG_BIAS_DISABLE:
			return rk_set_pull(bank,local,RK_PULL_DISABLE);
		case PIN_CONFIG_BIAS_PULL_UP:
			if(argument)return rk_set_pull(bank,local,RK_PULL_UP);
			return EINVAL;
		case PIN_CONFIG_BIAS_PULL_DOWN:
			if(argument)return rk_set_pull(bank,local,RK_PULL_DOWN);
			return EINVAL;
		case PIN_CONFIG_DRIVE_STRENGTH:
			return rk_set_drive(bank,local,argument);
		case PIN_CONFIG_INPUT_ENABLE:
			if(argument)return rk_set_gpio_direction(bank,local,true,false,false);
			return ENOTSUP;
		case PIN_CONFIG_OUTPUT_ENABLE:
			if(argument)return rk_set_gpio_direction(bank,local,false,false,true);
			return ENOTSUP;
		case PIN_CONFIG_OUTPUT:
			return rk_set_gpio_direction(bank,local,false,!!argument,false);
		default:return ENOTSUP;
	}
}

static int rk_gpio_request_enable(pinctrl_dev*pctldev,unsigned pin){
	struct rockchip_pinctrl*info=pinctrl_get_drvdata(pctldev);
	struct rockchip_pin_bank*bank=rk_bank_by_pin(info,pin);
	if(bank)return rk_set_mux(bank,pin-bank->pin_base,0);
	return EINVAL;
}

static int rk_gpio_set_direction(pinctrl_dev*pctldev,unsigned pin,bool input){
	struct rockchip_pinctrl*info=pinctrl_get_drvdata(pctldev);
	struct rockchip_pin_bank*bank=rk_bank_by_pin(info,pin);
	(void)input;
	if(bank)return rk_set_mux(bank,pin-bank->pin_base,0);
	return EINVAL;
}

static const pinctrl_ops rk_pinctrl_ops={
	.gpio_request_enable=rk_gpio_request_enable,
	.gpio_set_direction=rk_gpio_set_direction,
	.pin_config_set=rk_pin_config_set,
	.dt_node_apply=rk_dt_node_apply,
};

static int rk_optional_syscon(device*dev,const char*property,regmap**map){
	int count=of_count_u32(&dev->of,property);
	if(count==-FDT_ERR_NOTFOUND){
		*map=NULL;
		return 0;
	}
	if(count!=1)return EINVAL;
	errno=0;
	*map=syscon_regmap_lookup_by_phandle(dev,property);
	return *map?0:(errno?:EPROBE_DEFER);
}

static int rk_map_resources(struct rockchip_pinctrl*info){
	regmap_config config={.reg_bits=32,.val_bits=32,.reg_stride=4};
	device_mem*mem=info->dev->res;
	int grf_count=of_count_u32(&info->dev->of,"rockchip,grf"),r;
	if(grf_count>=0){
		if(grf_count!=1)return EINVAL;
		errno=0;
		info->regmap_base=syscon_regmap_lookup_by_phandle(info->dev,"rockchip,grf");
		if(!info->regmap_base)return errno?:EPROBE_DEFER;
	}else{
		if(grf_count!=-FDT_ERR_NOTFOUND)return EINVAL;
		if(!mem||mem->length<4||mem->length-4>UINT32_MAX||mem->length>SIZE_MAX)return ENODEV;
		config.max_register=(uint32_t)mem->length-4;
		info->owned_base=regmap_init_mmio(info->dev,(void*)(uintptr_t)mem->base,(size_t)mem->length,&config);
		if(!info->owned_base)return errno?:ENOMEM;
		info->regmap_base=info->owned_base;
		if(info->ctrl->type==RK3188&&mem->length<0x200){
			unsigned i;
			if(!mem->next)return ENODEV;
			mem=mem->next;
			if(mem->length<4||mem->length-4>UINT32_MAX||mem->length>SIZE_MAX)return EOVERFLOW;
			config.max_register=(uint32_t)mem->length-4;
			info->owned_pull=regmap_init_mmio(&info->pull_map_owner,(void*)(uintptr_t)mem->base,(size_t)mem->length,&config);
			if(!info->owned_pull)return errno?:ENOMEM;
			info->regmap_pull=info->owned_pull;
			for(i=0;i<info->ctrl->nr_banks;i++)
				info->ctrl->pin_banks[i].regmap_pull=info->owned_pull;
		}
	}
	if((r=rk_optional_syscon(info->dev,"rockchip,pmu",&info->regmap_pmu))!=0)
		return r;
	return rk_optional_syscon(info->dev,"rockchip,ioc1",&info->regmap_ioc1);
}

static int rk_clone_soc(struct rockchip_pinctrl*info,const struct rockchip_pin_ctrl*source){
	struct rockchip_pin_ctrl*ctrl;
	struct rockchip_pin_bank*bank;
	int grf,pmu,drv_grf,drv_pmu;
	unsigned i,j;
	if(!source||!source->pin_banks||!source->nr_banks)return EINVAL;
	if(!(ctrl=zalloc(sizeof(*ctrl))))return ENOMEM;
	memcpy(ctrl,source,sizeof(*ctrl));
	if(!(ctrl->pin_banks=zalloc(sizeof(*ctrl->pin_banks)*ctrl->nr_banks))){
		free(ctrl);
		return ENOMEM;
	}
	memcpy(ctrl->pin_banks,source->pin_banks,sizeof(*ctrl->pin_banks)*ctrl->nr_banks);
	ctrl->nr_pins=0,info->ctrl=ctrl;
	grf=ctrl->grf_mux_offset,pmu=ctrl->pmu_mux_offset;
	drv_grf=ctrl->grf_drv_offset,drv_pmu=ctrl->pmu_drv_offset;
	for(i=0;i<ctrl->nr_banks;i++){
		unsigned bank_pins=0;
		bank=&ctrl->pin_banks[i];
		bank->drvdata=info,bank->pin_base=ctrl->nr_pins;
		bank->recalced_mask=0,bank->route_mask=0;
		ctrl->nr_pins+=bank->nr_pins;
		for(j=0;j<4&&bank_pins<bank->nr_pins;j++,bank_pins+=8){
			struct rockchip_iomux*iom=&bank->iomux[j];
			struct rockchip_drv*drv=&bank->drv[j];
			bool from_pmu=!!(iom->type&(IOMUX_SOURCE_PMU|IOMUX_L_SOURCE_PMU));
			int increment;
			if(iom->offset>=0){
				if(from_pmu)pmu=iom->offset;
				else grf=iom->offset;
			}
			else iom->offset=from_pmu?pmu:grf;
			if(drv->offset>=0){
				if(iom->type&IOMUX_SOURCE_PMU)drv_pmu=drv->offset;
				else drv_grf=drv->offset;
			}else drv->offset=iom->type&IOMUX_SOURCE_PMU?drv_pmu:drv_grf;
			increment=iom->type&(IOMUX_WIDTH_4BIT|IOMUX_WIDTH_3BIT|
				IOMUX_WIDTH_2BIT)?8:4;
			if(from_pmu)pmu+=increment;else grf+=increment;
			increment=drv->drv_type==DRV_TYPE_IO_1V8_3V0_AUTO||
				drv->drv_type==DRV_TYPE_IO_3V3_ONLY?8:4;
			if(iom->type&IOMUX_SOURCE_PMU)drv_pmu+=increment;
			else drv_grf+=increment;
		}
		for(j=0;j<ctrl->niomux_recalced;j++)
			if(ctrl->iomux_recalced[j].num==bank->bank_num)
				bank->recalced_mask|=BIT(ctrl->iomux_recalced[j].pin);
		for(j=0;j<ctrl->niomux_routes;j++)
			if(ctrl->iomux_routes[j].bank_num==bank->bank_num)
				bank->route_mask|=BIT(ctrl->iomux_routes[j].pin);
	}
	return 0;
}

static void rk_release(struct rockchip_pinctrl*info){
	if(!info)return;
	if(info->pctldev)(void)pinctrl_unregister(info->pctldev);
	if(info->owned_pull)(void)regmap_exit(info->owned_pull);
	if(info->owned_base)(void)regmap_exit(info->owned_base);
	free(info->pin_names),free(info->pins);
	if(info->ctrl){
		free(info->ctrl->pin_banks);
		free(info->ctrl);
	}
	memzero(info,sizeof(*info));
}

static int rk_pinctrl_probe(device*dev){
	struct rockchip_pinctrl*info;
	const struct rockchip_pin_ctrl*source;
	unsigned i,j;
	int r;
	if(!dev||!(info=dev->data)||!dev->of.match||!(source=dev->of.match->data))return EINVAL;
	memzero(info,sizeof(*info));
	info->dev=dev;
	if((r=rk_clone_soc(info,source))!=0)goto fail;
	if((r=rk_map_resources(info))!=0)goto fail;
	info->pins=zalloc(sizeof(*info->pins)*info->ctrl->nr_pins);
	info->pin_names=zalloc(sizeof(*info->pin_names)*info->ctrl->nr_pins);
	if(!info->pins||!info->pin_names){
		r=ENOMEM;
		goto fail;
	}
	for(i=0;i<info->ctrl->nr_banks;i++){
		struct rockchip_pin_bank*bank=&info->ctrl->pin_banks[i];
		for(j=0;j<bank->nr_pins;j++){
			unsigned pin=bank->pin_base+j;
			snprintf(info->pin_names[pin],sizeof(info->pin_names[pin]),"gpio%u-%u",bank->bank_num,j);
			info->pins[pin]=(pinctrl_pin_desc){
				.number=pin,
				.name=info->pin_names[pin],
			};
		}
	}
	info->desc=(pinctrl_desc){
		.name=info->ctrl->label,
		.pins=info->pins,
		.npins=info->ctrl->nr_pins,
		.ops=&rk_pinctrl_ops,
	};
	info->pctldev=pinctrl_register(&info->desc,dev,info);
	if(!info->pctldev){
		r=errno?:ENOMEM;
		goto fail;
	}
	dev_info(dev,"Rockchip pinctrl %s: %u banks, %u pins",info->ctrl->label,info->ctrl->nr_banks,info->ctrl->nr_pins);
	return 0;
fail:
	rk_release(info);
	return r;
}

static const of_match rk_pinctrl_of_match[]={
	{"rockchip,px30-pinctrl",&px30_pin_ctrl},
	{"rockchip,rv1103b-pinctrl",&rv1103b_pin_ctrl},
	{"rockchip,rv1108-pinctrl",&rv1108_pin_ctrl},
	{"rockchip,rv1126-pinctrl",&rv1126_pin_ctrl},
	{"rockchip,rk2928-pinctrl",&rk2928_pin_ctrl},
	{"rockchip,rk3036-pinctrl",&rk3036_pin_ctrl},
	{"rockchip,rk3066a-pinctrl",&rk3066a_pin_ctrl},
	{"rockchip,rk3066b-pinctrl",&rk3066b_pin_ctrl},
	{"rockchip,rk3128-pinctrl",&rk3128_pin_ctrl},
	{"rockchip,rk3188-pinctrl",&rk3188_pin_ctrl},
	{"rockchip,rk3228-pinctrl",&rk3228_pin_ctrl},
	{"rockchip,rk3288-pinctrl",&rk3288_pin_ctrl},
	{"rockchip,rk3308-pinctrl",&rk3308_pin_ctrl},
	{"rockchip,rk3328-pinctrl",&rk3328_pin_ctrl},
	{"rockchip,rk3368-pinctrl",&rk3368_pin_ctrl},
	{"rockchip,rk3399-pinctrl",&rk3399_pin_ctrl},
	{"rockchip,rk3506-pinctrl",&rk3506_pin_ctrl},
	{"rockchip,rk3528-pinctrl",&rk3528_pin_ctrl},
	{"rockchip,rk3562-pinctrl",&rk3562_pin_ctrl},
	{"rockchip,rk3568-pinctrl",&rk3568_pin_ctrl},
	{"rockchip,rk3576-pinctrl",&rk3576_pin_ctrl},
	{"rockchip,rk3588-pinctrl",&rk3588_pin_ctrl},
	{NULL,NULL},
};

static driver rk_pinctrl_driver={
	.id="rockchip-pinctrl",
	.name="Rockchip pin controller",
	.type=DRIVER_PINCTRL,
	.data_size=sizeof(struct rockchip_pinctrl),
	.of=(of_match*)rk_pinctrl_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
	.probe=rk_pinctrl_probe,
};

REGISTER_DRIVER(rk_pinctrl_driver);

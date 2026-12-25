/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-tsadc"
#include"rockchip-tsadc.h"

static int tsadc_read_efuse(of_node*node,const char*name,int*value){
	nvmem_cell*cell;
	uint8_t*data;
	size_t length;
	uint32_t raw=0;
	int r;
	if(unlikely(!node||!name||!value))return EINVAL;
	errno=0;
	cell=of_nvmem_cell_get(node,name);
	if(!cell){
		r=errno;
		if(!r)r=ENOENT;
		return r;
	}
	data=nvmem_cell_read(cell,&length);
	nvmem_cell_put(cell);
	if(!data){
		r=errno;
		if(!r)r=EIO;
		return r;
	}
	if(length>sizeof(raw)){
		free(data);
		return ERANGE;
	}
	for(size_t i=0;i<length;i++)raw|=(uint32_t)data[i]<<(8U*i);
	free(data);
	*value=(int)raw;
	return 0;
}

static int tsadc_apply_trim(
	const rockchip_tsadc*d,unsigned channel,int temperature,int*adjusted
){
	int trim;
	if(unlikely(!d||!adjusted||channel>=TSADC_MAX_CHANNELS))return EINVAL;
	trim=d->trim_temp[channel];
	if((trim>0&&temperature>INT_MAX-trim)||(trim<0&&temperature<INT_MIN-trim))return ERANGE;
	*adjusted=temperature+trim;
	return 0;
}

static int tsadc_remove_trim(
	const rockchip_tsadc*d,unsigned channel,int temperature,int*adjusted
){
	int trim;
	if(unlikely(!d||!adjusted||channel>=TSADC_MAX_CHANNELS))return EINVAL;
	trim=d->trim_temp[channel];
	if((trim>0&&temperature<INT_MIN+trim)||(trim<0&&temperature>INT_MAX+trim))return ERANGE;
	*adjusted=temperature-trim;
	return 0;
}

static int tsadc_configure_trim(rockchip_tsadc*d){
	fdt tree;
	of_node child;
	int node;
	int value;
	int r;
	int fallback=0;
	if(!d->variant->trim_slope)return 0;
	d->trim_base=30;
	d->trim_base_frac=0;
	errno=0;
	r=tsadc_read_efuse(&d->dev->of,"trim_base",&value);
	if(r==0)d->trim_base=value;
	else if(r!=ENOENT)return r;
	r=tsadc_read_efuse(&d->dev->of,"trim_base_frac",&value);
	if(r==0)d->trim_base_frac=value;
	else if(r!=ENOENT)return r;
	r=tsadc_read_efuse(&d->dev->of,"trim",&value);
	if(r==0&&value){
		fallback=d->variant->trim_slope*tsadc_get_trim_code(
			&d->variant->table,value,d->trim_base,d->trim_base_frac
		);
	}
	for(unsigned i=0;i<d->variant->channels;i++)
		d->trim_temp[d->variant->channel_offset+i]=fallback;
	tree=of_node_get_fdt(&d->dev->of);
	if(!tree)return 0;
	for(
		node=fdt_first_subnode(tree,d->dev->of.node);node>=0;
		node=fdt_next_subnode(tree,node)
	){
		uint32_t channel;
		child=(of_node){.fdt=d->dev->of.fdt,.node=node};
		if(of_read_u32(&child,"reg",&channel)!=0||channel<d->variant->channel_offset||channel>=d->variant->channel_offset+d->variant->channels)continue;
		r=tsadc_read_efuse(&child,"trim",&value);
		if(r==ENOENT)continue;
		if(r!=0)return r;
		if(value)d->trim_temp[channel]=d->variant->trim_slope*tsadc_get_trim_code(&d->variant->table,value,d->trim_base,d->trim_base_frac);
	}
	return 0;
}

static int tsadc_set_tshut(rockchip_tsadc*d,unsigned channel,int temperature){
	uint32_t code;
	int adjusted,value;
	if((value=tsadc_apply_trim(d,channel,temperature,&adjusted))!=0)return value;
	code=tsadc_temp_to_code(&d->variant->table,adjusted);
	if(code==d->variant->table.mask)return ERANGE;
	if(d->variant->new_layout){
		tsadc_write(d,TSADCV3_COMP_SHUT(channel),code);
		tsadc_write(d,TSADCV3_AUTO_SRC_CON,TSADC_AUTO_SRC_NEW(channel)|TSADC_AUTO_SRC_NEW_MASK(channel));
	}else{
		tsadc_write(d,TSADCV2_COMP_SHUT(channel),code);
		value=tsadc_read(d,TSADCV2_AUTO_CON)|TSADC_AUTO_SRC_OLD(channel);
		tsadc_write(d,TSADCV2_AUTO_CON,value);
	}
	return 0;
}

static int tsadc_get_temperature(
	thermal_device*thermal,unsigned channel,int*temperature
){
	rockchip_tsadc*d=thermal->private;
	uint32_t code;
	int r,adjusted;
	if(unlikely(!d||!temperature||channel<d->variant->channel_offset||channel>=d->variant->channel_offset+d->variant->channels))return EINVAL;
	code=tsadc_read(d,d->variant->new_layout?TSADCV3_DATA(channel):TSADCV2_DATA(channel));
	r=tsadc_code_to_temp(&d->variant->table,code,&adjusted);
	if(r)return r;
	if((r=tsadc_remove_trim(d,channel,adjusted,temperature))!=0)return r;
	return 0;
}

static int tsadc_set_high_trip(
	thermal_device*thermal,unsigned channel,int temperature
){
	rockchip_tsadc*d=thermal->private;
	uint32_t code;
	int value,r,adjusted;
	if(unlikely(!d||channel<d->variant->channel_offset||channel>=d->variant->channel_offset+d->variant->channels))return EINVAL;
	if(d->variant->new_layout){
		if(temperature==INT_MAX){
			tsadc_write(d,TSADCV3_HT_INT_EN,TSADC_INT_SRC_MASK(channel));
			return 0;
		}
		if((r=tsadc_apply_trim(d,channel,temperature,&adjusted))!=0)
			return r;
		code=tsadc_temp_to_code(&d->variant->table,adjusted);
		if(code==d->variant->table.mask)return ERANGE;
		tsadc_write(d,TSADCV3_COMP_INT(channel),code);
		tsadc_write(d,TSADCV3_HT_INT_EN,TSADC_INT_SRC(channel)|TSADC_INT_SRC_MASK(channel));
	}else{
		value=tsadc_read(d,TSADCV2_INT_EN);
		if(temperature==INT_MAX){
			tsadc_write(d,TSADCV2_INT_EN,value&~TSADC_INT_SRC(channel));
			return 0;
		}
		if((r=tsadc_apply_trim(d,channel,temperature,&adjusted))!=0)
			return r;
		code=tsadc_temp_to_code(&d->variant->table,adjusted);
		if(code==d->variant->table.mask)return ERANGE;
		tsadc_write(d,TSADCV2_COMP_INT(channel),code);
		tsadc_write(d,TSADCV2_INT_EN,value|TSADC_INT_SRC(channel));
	}
	return 0;
}

static const thermal_ops tsadc_thermal_ops={
	.get_temp=tsadc_get_temperature,
	.set_high_trip=tsadc_set_high_trip,
};

static int tsadc_reset_all(rockchip_tsadc*d){
	unsigned asserted=0;
	int r;
	for(;asserted<d->reset_count;asserted++)
		if((r=reset_control_assert(d->resets[asserted]))!=0)goto unwind;
	usleep(15);
	for(unsigned i=0;i<d->reset_count;i++)
		if((r=reset_control_deassert(d->resets[i]))!=0){
			for(unsigned j=0;j<=i;j++)
				(void)reset_control_assert(d->resets[j]);
			return r;
		}
	return 0;
unwind:
	while(asserted)reset_control_deassert(d->resets[--asserted]);
	return r;
}

static int tsadc_cleanup(rockchip_tsadc*d){
	int r;
	if(!d)return EINVAL;
	if(d->thermal.registered){
		if((r=thermal_device_unregister(&d->thermal))!=0)return r;
	}
	if(d->irq_registered){
		if((r=irq_unregister_handler(d->irq,tsadc_irq_handler,d))!=0&&r!=ENOENT)
			return r;
		d->irq_registered=false;
	}
	for(unsigned i=0;i<d->reset_count;i++)
		if((r=reset_control_assert(d->resets[i]))!=0)return r;
	if(d->pclk_on)clk_disable_unprepare(d->pclk),d->pclk_on=false;
	clk_put(d->pclk),d->pclk=NULL;
	if(d->clock_on)clk_disable_unprepare(d->clock),d->clock_on=false;
	clk_put(d->clock),d->clock=NULL;
	for(unsigned i=0;i<d->reset_count;i++)
		reset_control_put(d->resets[i]),d->resets[i]=NULL;
	d->reset_count=0;
	return 0;
}

static int tsadc_probe(device*dev){
	rockchip_tsadc*d;
	uint32_t value;
	uint64_t required;
	irq_type type;
	int count,r,cleanup_r;
	bool initialized=false;
	if(unlikely(!dev||!(d=dev->data)||!dev->res||!dev->of.match||!(d->variant=dev->of.match->data)))RET(ENODEV);
	required=d->variant->init==TSADC_INIT_V11?0x214U:
		(d->variant->new_layout?0x15cU:0x70U);
	if(dev->res->length<required)RET(ERANGE);
	d->dev=dev,d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->tshut_temp=d->variant->default_tshut;
	d->tshut_mode=d->variant->default_mode;
	d->tshut_polarity=d->variant->default_polarity;
	if(of_read_u32(&dev->of,"rockchip,hw-tshut-temp",&value)==0){
		if(value>INT_MAX)RET(ERANGE);
		d->tshut_temp=(int)value;
	}
	if(of_read_u32(&dev->of,"rockchip,hw-tshut-mode",&value)==0){
		if(value>1U)RET(EINVAL);
		d->tshut_mode=(uint8_t)value;
	}
	if(of_read_u32(&dev->of,"rockchip,hw-tshut-polarity",&value)==0){
		if(value>1U)RET(EINVAL);
		d->tshut_polarity=(uint8_t)value;
	}
	if((r=tsadc_configure_trim(d))!=0)goto fail;
	d->grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,grf");
	if(!d->grf&&d->variant->grf_required){
		r=errno;
		if(!r)r=EPROBE_DEFER;
		return r;
	}
	if(!d->grf)errno=0;
	d->clock=clk_get(dev,"tsadc");
	if(!d->clock){
		r=errno;
		if(!r)r=EPROBE_DEFER;
		goto fail;
	}
	d->pclk=clk_get(dev,"apb_pclk");
	if(!d->pclk){
		r=errno;
		if(!r)r=EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(d->clock))!=0)goto fail;
	d->clock_on=true;
	if((r=clk_prepare_enable(d->pclk))!=0)goto fail;
	d->pclk_on=true;
	count=of_count_phandle_with_args(&dev->of,"resets","#reset-cells");
	if(count<=0||count>(int)TSADC_MAX_RESETS){
		r=EINVAL;
		goto fail;
	}
	for(int i=0;i<count;i++){
		d->resets[i]=reset_control_get_index(dev,(unsigned)i);
		if(!d->resets[i]){
			r=errno;
			if(!r)r=EPROBE_DEFER;
			goto fail;
		}
		d->reset_count++;
	}
	if((r=tsadc_reset_all(d))!=0)goto fail;
	tsadc_initialize(d);
	initialized=true;
	for(unsigned i=0;i<d->variant->channels;i++){
		unsigned channel=d->variant->channel_offset+i;
		if((r=tsadc_set_mode(d,channel,d->tshut_mode))!=0)goto fail;
		if((r=tsadc_set_tshut(d,channel,d->tshut_temp))!=0)goto fail;
	}
	if((r=of_irq_get(&dev->of,0,&d->irq,&type))!=0)goto fail;
	if((r=irq_register(d->irq,tsadc_irq_handler,d,"rockchip-tsadc"))!=0)
		goto fail;
	d->irq_registered=true;
	tsadc_irq_ack(d);
	d->thermal=(thermal_device){
		.name=dev->id,
		.dev=dev,
		.ops=&tsadc_thermal_ops,
		.private=d,
		.channel_base=d->variant->channel_offset,
		.channels=d->variant->channels,
	};
	if((r=thermal_device_register(&d->thermal))!=0)goto fail;
	tsadc_set_control(d,true);
	d->control_enabled=true;
	irq_enable(d->irq);
	dev_info(dev,"Rockchip TSADC (%u channel%s, tshut %d mC via %s)",d->variant->channels,d->variant->channels==1?"":"s",d->tshut_temp,d->tshut_mode?"GPIO":"CRU");
	return 0;
fail:
	if(initialized)tsadc_set_control(d,false);
	if((cleanup_r=tsadc_cleanup(d))!=0)return cleanup_r;
	return r;
}

static int tsadc_remove(device*dev){
	rockchip_tsadc*d=dev?dev->data:NULL;
	int r;
	if(unlikely(!d||d->dev!=dev))return EINVAL;
	if(d->thermal.registered&&(r=thermal_device_unregister(&d->thermal))!=0)return r;
	if(d->control_enabled){
		tsadc_set_control(d,false);
		d->control_enabled=false;
	}
	return tsadc_cleanup(d);
}

static of_match tsadc_matches[]={
	{"rockchip,px30-tsadc",&px30_data},
	{"rockchip,rv1108-tsadc",&rv1108_data},
	{"rockchip,rk3228-tsadc",&rk3228_data},
	{"rockchip,rk3288-tsadc",&rk3288_data},
	{"rockchip,rk3328-tsadc",&rk3328_data},
	{"rockchip,rk3366-tsadc",&rk3366_data},
	{"rockchip,rk3368-tsadc",&rk3368_data},
	{"rockchip,rk3399-tsadc",&rk3399_data},
	{"rockchip,rk3528-tsadc",&rk3528_data},
	{"rockchip,rk3568-tsadc",&rk3568_data},
	{"rockchip,rk3576-tsadc",&rk3576_data},
	{"rockchip,rk3588-tsadc",&rk3588_data},
	{NULL,NULL},
};

static driver tsadc_driver={
	.id="rockchip-tsadc",
	.name="Rockchip thermal sensor ADC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_tsadc),
	.probe=tsadc_probe,
	.remove=tsadc_remove,
	.of=tsadc_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(tsadc_driver);

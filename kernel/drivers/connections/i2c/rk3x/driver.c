/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Rockchip RK3xxx I2C platform integration.
 */

#define TAG "rk3x-i2c"
#include"rk3x-i2c.h"
#include<kernel/core/of.h>

static int rk_i2c_alias_id(of_node*node){
	fdt tree=of_node_get_fdt(node);
	char target[512];
	int aliases,property;
	if(
		!tree||of_node_full_name(node,target,sizeof(target))<0||
		(aliases=of_path_offset(tree,"/aliases"))<0
	)return -1;
	for(
		property=fdt_first_property_offset(tree,aliases);property>=0;
		property=fdt_next_property_offset(tree,property)
	){
		const char*name=NULL;
		const char*value;
		int length,id=0;
		value=fdt_getprop_by_offset(tree,property,&name,&length);
		if(!value||!name||length<=0||strncmp(name,"i2c",3)||strcmp(value,target))continue;
		if(!name[3])continue;
		for(size_t i=3;name[i];i++){
			if(name[i]<'0'||name[i]>'9'){
				id=-1;
				break;
			}
			id=id*10+(name[i]-'0');
		}
		if(id>=0)return id;
	}
	return -1;
}

static int rk_i2c_setup_grf(rk_i2c*d,int bus_id){
	regmap*grf;
	uint32_t value;
	int r;
	if(d->soc->grf_offset<0)return 0;
	if(bus_id<0)return EINVAL;
	errno=0;
	if(!(grf=syscon_regmap_lookup_by_phandle(d->dev,"rockchip,grf")))return errno?:EPROBE_DEFER;
	if(d->soc->rv1126_grf&&bus_id==2)value=BIT(20)|BIT(4);
	else{
		if(bus_id>4)return ERANGE;
		value=BIT(27U+(unsigned)bus_id)|BIT(11U+(unsigned)bus_id);
	}
	r=regmap_write(grf,(uint32_t)d->soc->grf_offset,value);
	return r;
}

static const rk_i2c_soc_data rv1108_data={.grf_offset=-1,.timing_v1=true};
static const rk_i2c_soc_data rv1126_data={.grf_offset=0x118,.timing_v1=true,.rv1126_grf=true};
static const rk_i2c_soc_data rk3066_data={.grf_offset=0x154};
static const rk_i2c_soc_data rk3188_data={.grf_offset=0x0a4};
static const rk_i2c_soc_data rk3228_data={.grf_offset=-1};
static const rk_i2c_soc_data rk3288_data={.grf_offset=-1};
static const rk_i2c_soc_data rk3399_data={.grf_offset=-1,.timing_v1=true};

static const of_match rk_i2c_of_match[]={
	{"rockchip,rv1108-i2c",&rv1108_data},
	{"rockchip,rv1126-i2c",&rv1126_data},
	{"rockchip,rk3066-i2c",&rk3066_data},
	{"rockchip,rk3188-i2c",&rk3188_data},
	{"rockchip,rk3228-i2c",&rk3228_data},
	{"rockchip,rk3288-i2c",&rk3288_data},
	{"rockchip,rk3399-i2c",&rk3399_data},
	{NULL,NULL},
};

static int rk_i2c_release(rk_i2c*d){
	uintn_t flags;
	int r;
	if(d->adapter.registered&&(r=i2c_del_adapter(&d->adapter))!=0)return r;
	if(d->irq_claimed){
		if(d->irq_armed){
			irq_disable(d->irq);
			d->irq_armed=false;
		}
		flags=spinlock_lock_irqsave(&d->state_lock);
		rk_i2c_write(d,RK_I2C_IEN,0);
		rk_i2c_clean_pending(d);
		rk_i2c_write(d,RK_I2C_CON,rk_i2c_read(d,RK_I2C_CON)&RK_I2C_CON_TUNING_MASK);
		d->msg=NULL;
		d->busy=false;
		d->state=RK_I2C_IDLE;
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		if((r=irq_unregister_handler(d->irq,rk_i2c_irq_handler,d))!=0&&r!=ENOENT)return r;
		d->irq_claimed=false;
	}
	if(d->pclk&&d->pclk!=d->clock){
		if(d->pclk_enabled){
			clk_disable_unprepare(d->pclk);
			d->pclk_enabled=false;
		}
		clk_put(d->pclk);
	}
	if(d->clock){
		if(d->clock_enabled){
			clk_disable_unprepare(d->clock);
			d->clock_enabled=false;
		}
		clk_put(d->clock);
	}
	d->clock=d->pclk=NULL;
	return 0;
}

static int rk_i2c_probe(device*dev){
	rk_i2c*d;
	unsigned irq;
	irq_type type;
	int bus_id,cleanup,r;
	if(!dev||!(d=dev->data)||!dev->res||dev->res->next||dev->res->length<RK_I2C_RXBUFFER+RK_I2C_CHUNK)return ENODEV;
	memzero(d,sizeof(*d));
	d->dev=dev,d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->soc=dev->of.match?dev->of.match->data:NULL;
	if(!d->soc)return EINVAL;
	bus_id=rk_i2c_alias_id(&dev->of);
	if((r=rk_i2c_setup_grf(d,bus_id))!=0)return r;
	if(d->soc->timing_v1){
		if(!(d->clock=clk_get(dev,"i2c")))return errno?:EPROBE_DEFER;
		if(!(d->pclk=clk_get(dev,"pclk"))){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}else{
		if(!(d->clock=clk_get(dev,NULL)))return errno?:EPROBE_DEFER;
		d->pclk=d->clock;
	}
	if((r=clk_prepare_enable(d->clock))!=0)goto fail;
	d->clock_enabled=true;
	if(d->pclk!=d->clock){
		if((r=clk_prepare_enable(d->pclk))!=0)goto fail;
		d->pclk_enabled=true;
	}
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail;
	rk_i2c_parse_timings(d);
	if((r=rk_i2c_program_timings(d))!=0)goto fail;
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"rk3x-i2c");
	d->state=RK_I2C_IDLE,d->irq=IRQ_SPURIOUS;
	rk_i2c_write(d,RK_I2C_IEN,0);
	rk_i2c_clean_pending(d);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,rk_i2c_irq_handler,d,"rk3x-i2c"))!=0)goto fail;
	d->irq=irq,d->irq_type=type,d->irq_claimed=true;
	memzero(&d->adapter,sizeof(d->adapter));
	strlcpy(d->adapter.name,dev->id,sizeof(d->adapter.name));
	d->adapter.nr=bus_id;
	d->adapter.algo=&rk_i2c_algorithm;
	d->adapter.algo_data=d;
	d->adapter.dev=dev;
	d->adapter.of_node=&dev->of;
	d->adapter.retries=3;
	d->adapter.timeout_ms=RK_I2C_TIMEOUT_MS;
	if((r=i2c_add_adapter(&d->adapter))!=0)goto fail;
	dev_info(dev,"Rockchip RK3x I2C at 0x%"FMT_H64" (%u Hz, %s timing)",dev->res->real,d->timings.bus_hz,d->soc->timing_v1?"v1":"v0");
	return 0;
fail:
	cleanup=rk_i2c_release(d);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
}

static int rk_i2c_remove(device*dev){
	rk_i2c*d;
	if(unlikely(!dev||!(d=dev->data)))return EINVAL;
	return rk_i2c_release(d);
}

static driver rk_i2c_driver={
	.id="rk3x-i2c",
	.name="Rockchip RK3xxx I2C controller",
	.type=DRIVER_I2C_BUS,
	.data_size=sizeof(rk_i2c),
	.probe=rk_i2c_probe,
	.remove=rk_i2c_remove,
	.of=(of_match*)rk_i2c_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rk_i2c_driver);

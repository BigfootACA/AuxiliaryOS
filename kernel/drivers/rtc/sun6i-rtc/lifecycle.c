/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "sun6i-rtc"
#include"sun6i-rtc-internal.h"

static unsigned sun6i_losc_get_parent(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(!rtc||hw->num_parents<2)return 0;
	return !!(sun6i_rtc_readl(rtc,SUN6I_LOSC_CTRL)&SUN6I_LOSC_CTRL_EXT_OSC);
}

static int sun6i_losc_set_parent(clk_hw*hw,unsigned index){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	uint32_t value;
	uintn_t flags;
	if(unlikely(!rtc||index>=hw->num_parents||rtc->variant->linear_day))
		return EINVAL;
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	value=sun6i_rtc_readl(rtc,SUN6I_LOSC_CTRL);
	value=(value&~SUN6I_LOSC_CTRL_EXT_OSC)|SUN6I_LOSC_CTRL_KEY;
	if(index)value|=SUN6I_LOSC_CTRL_EXT_OSC;
	if(rtc->variant->has_losc_en){
		value&=~SUN6I_LOSC_CTRL_EXT_LOSC_EN;
		if(index)value|=SUN6I_LOSC_CTRL_EXT_LOSC_EN;
	}
	sun6i_rtc_writel(rtc,SUN6I_LOSC_CTRL,value);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	return 0;
}

static const clk_ops sun6i_losc_ops={
	.recalc_rate=sun6i_losc_rate,
	.get_parent=sun6i_losc_get_parent,
	.set_parent=sun6i_losc_set_parent,
};

static int sun6i_clock_name(
	sun6i_rtc*rtc,unsigned index,const char*default_name
){
	char*name=of_read_string_index(&rtc->dev->of,"clock-output-names",(int)index,NULL);
	strlcpy(rtc->clock_names[index],name?:default_name,sizeof(rtc->clock_names[index]));
	free(name);
	return rtc->clock_names[index][0]?0:EINVAL;
}

static int sun6i_rtc_register_clocks(sun6i_rtc*rtc){
	static const char*legacy_defaults[]={"losc","osc32k-out","iosc"};
	static const char*modern_defaults[]={"osc32k","osc32k-fanout","iosc"};
	const char**defaults=rtc->variant->modern_clock?modern_defaults:legacy_defaults;
	uint32_t cells,value;
	clk_hw*iosc;
	int r;
	if(of_read_u32(&rtc->dev->of,"#clock-cells",&cells)<0)return 0;
	if(cells!=1)return EINVAL;
	for(unsigned i=0;i<3;i++)
		if((r=sun6i_clock_name(rtc,i,defaults[i]))!=0)return r;
	if(rtc->variant->modern_clock){
		if((r=sun6i_rtc_linear_clock_init(rtc))!=0)goto fail;
	}else{
		errno=0;
		rtc->external=clk_get_optional(rtc->dev,NULL);
		if(!rtc->external&&errno){
			r=errno;
			goto fail;
		}
		iosc=clk_fixed_rate_init(&rtc->iosc_fixed,rtc->clock_names[2],rtc->variant->rc_osc_rate);
		if(!iosc){
			r=errno?:EINVAL;
			goto fail;
		}
		if((r=clk_hw_register(iosc))!=0)goto fail;
		rtc->registered_clocks[rtc->registered_clock_count++]=iosc;
		rtc->clocks[2]=iosc;
		rtc->losc_parents[0]=iosc;
		if(rtc->external)rtc->losc_parents[1]=rtc->external->hw;
		rtc->losc=(clk_hw){
			.name=rtc->clock_names[0],
			.ops=&sun6i_losc_ops,
			.parents=rtc->losc_parents,
			.num_parents=rtc->external?2U:1U,
			.private=rtc,
		};
		if((r=clk_hw_register(&rtc->losc))!=0)goto fail;
		rtc->registered_clocks[rtc->registered_clock_count++]=&rtc->losc;
		rtc->clocks[0]=&rtc->losc;
		if(rtc->variant->has_out_clk){
			clk_gate_init(
				&rtc->out_gate,rtc->clock_names[1],&rtc->losc,
				(volatile uint32_t*)(rtc->base+SUN6I_LOSC_OUT_GATING),0,0
			);
			if((r=clk_hw_register(&rtc->out_gate.hw))!=0)goto fail;
			rtc->registered_clocks[rtc->registered_clock_count++]=&rtc->out_gate.hw;
			rtc->clocks[1]=&rtc->out_gate.hw;
		}
		if(rtc->variant->has_auto_swt){
			value=sun6i_rtc_readl(rtc,SUN6I_LOSC_CTRL)|SUN6I_LOSC_CTRL_KEY|SUN6I_LOSC_CTRL_AUTO_SWT_BYPASS;
			sun6i_rtc_writel(rtc,SUN6I_LOSC_CTRL,value);
		}
		if(rtc->external&&(r=sun6i_losc_set_parent(&rtc->losc,1))!=0)goto fail;
	}
	rtc->provider=(clk_provider){
		.dev=rtc->dev,
		.of_fdt=of_node_get_fdt(&rtc->dev->of),
		.of_node=rtc->dev->of.node,
		.of_node_valid=true,
		.clocks=rtc->clocks,
		.num_clocks=ARRAY_SIZE(rtc->clocks),
		.clock_cells=1,
	};
	if((r=clk_provider_register(&rtc->provider))!=0)goto fail;
	rtc->provider_registered=true;
	if(rtc->variant->modern_clock&&(r=sun6i_rtc_linear_clock_enable(rtc))!=0)goto fail;
	return 0;
fail:
	sun6i_rtc_linear_clock_disable(rtc);
	if(rtc->provider_registered){
		(void)clk_provider_unregister(&rtc->provider);
		rtc->provider_registered=false;
	}
	(void)clk_hw_bulk_unregister(rtc->registered_clocks,rtc->registered_clock_count);
	for(unsigned i=0;i<ARRAY_SIZE(rtc->registered_clocks);i++)rtc->registered_clocks[i]=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(rtc->clocks);i++)rtc->clocks[i]=NULL;
	rtc->registered_clock_count=0;
	if(rtc->variant->modern_clock)sun6i_rtc_linear_clock_release(rtc);
	else clk_put(rtc->external),rtc->external=NULL;
	return r;
}

static int sun6i_rtc_unregister_clocks(sun6i_rtc*rtc,bool strict){
	bool provider_removed=false,clock_was_on=rtc->rtc_clock_on;
	int r;
	sun6i_rtc_linear_clock_disable(rtc);
	if(rtc->provider_registered){
		if((r=clk_provider_unregister(&rtc->provider))!=0){
			if(clock_was_on)(void)sun6i_rtc_linear_clock_enable(rtc);
			if(strict)return r;
			return 0;
		}
		rtc->provider_registered=false;
		provider_removed=true;
	}
	if((r=clk_hw_bulk_unregister(rtc->registered_clocks,rtc->registered_clock_count))!=0){
		if(strict&&provider_removed){
			(void)clk_provider_register(&rtc->provider);
			rtc->provider_registered=rtc->provider.registered;
		}
		if(clock_was_on)(void)sun6i_rtc_linear_clock_enable(rtc);
		return strict?r:0;
	}
	for(unsigned i=0;i<ARRAY_SIZE(rtc->registered_clocks);i++)rtc->registered_clocks[i]=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(rtc->clocks);i++)rtc->clocks[i]=NULL;
	rtc->registered_clock_count=0;
	if(rtc->variant->modern_clock)sun6i_rtc_linear_clock_release(rtc);
	else clk_put(rtc->external),rtc->external=NULL;
	return 0;
}

static void sun6i_rtc_hw_init(sun6i_rtc*rtc){
	sun6i_rtc_writel(rtc,SUN6I_ALRM_COUNTER,0);
	if(rtc->variant->linear_day)
		sun6i_rtc_writel(rtc,SUN6I_ALRM_COUNTER_HMS,0);
	sun6i_rtc_writel(rtc,SUN6I_ALRM_EN,0);
	sun6i_rtc_writel(rtc,SUN6I_ALRM_IRQ_EN,0);
	sun6i_rtc_writel(rtc,SUN6I_ALRM1_EN,0);
	sun6i_rtc_writel(rtc,SUN6I_ALRM1_IRQ_EN,0);
	sun6i_rtc_writel(rtc,SUN6I_ALRM_IRQ_STA,SUN6I_ALRM_IRQ_STA_CNT_PENDING);
	sun6i_rtc_writel(rtc,SUN6I_ALRM1_IRQ_STA,SUN6I_ALRM1_IRQ_STA_PENDING);
	sun6i_rtc_writel(rtc,SUN6I_ALARM_CONFIG,0);
}

static void sun6i_rtc_cleanup(sun6i_rtc*rtc){
	if(!rtc)return;
	if(rtc->irq_registered){
		irq_disable(rtc->irq);
		(void)irq_unregister_handler(rtc->irq,sun6i_rtc_alarm_irq,rtc);
		rtc->irq_registered=false;
	}
	if(rtc->rtc_registered){
		(void)rtc_unregister(rtc->dev);
		rtc->rtc_registered=false;
	}
	if(rtc->eeprom.registered)(void)eeprom_unregister_device(&rtc->eeprom);
	(void)sun6i_rtc_unregister_clocks(rtc,false);
	if(rtc->bus_clock_on){
		clk_disable_unprepare(rtc->bus);
		rtc->bus_clock_on=false;
	}
	clk_put(rtc->bus),rtc->bus=NULL;
}

static int sun6i_rtc_probe(device*dev){
	sun6i_rtc*rtc;
	irq_type irq_type;
	int r,rtc_r;
	if(unlikely(!dev||!(rtc=dev->data)||!dev->res||dev->res->length<SUN6I_REQUIRED_SIZE||!dev->of.match||!(rtc->variant=dev->of.match->data)))return ENODEV;
	rtc->dev=dev;
	rtc->base=(uint8_t*)(uintn_t)dev->res->base;
	spinlock_init(&rtc->hw_lock);
	mutex_init(&rtc->op_lock,"sun6i-rtc");
	errno=0;
	rtc->bus=clk_get_optional(dev,"bus");
	if(!rtc->bus&&errno){
		r=errno;
		goto fail;
	}
	if(rtc->bus){
		if((r=clk_prepare_enable(rtc->bus))!=0)goto fail;
		rtc->bus_clock_on=true;
	}
	if((r=sun6i_rtc_register_clocks(rtc))!=0)goto fail;
	if((r=of_irq_get(&dev->of,0,&rtc->irq,&irq_type))!=0)goto fail;
	if(irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(rtc->irq,irq_type))!=0&&r!=ENOTSUP)goto fail;
	sun6i_rtc_hw_init(rtc);
	if((r=irq_register(
		rtc->irq,sun6i_rtc_alarm_irq,rtc,"sun6i-rtc-alarm"
	))!=0)goto fail;
	rtc->irq_registered=true;
	irq_enable(rtc->irq);
	rtc->eeprom=(eeprom_device){
		.name=dev->id,
		.dev=dev,
		.ops=&sun6i_rtc_nvmem_ops,
		.priv=rtc,
		.size=SUN6I_GP_DATA_SIZE,
		.write_size=sizeof(uint32_t),
	};
	if((r=eeprom_register_device(&rtc->eeprom))!=0)goto fail;
	{
		rtc_ops ops=sun6i_rtc_ops;
		if(rtc->variant->linear_day)
			ops.alarm_range_max_sec=
				(int64_t)SUN6I_LINEAR_DAY_MAX*(int64_t)SUN6I_SECONDS_PER_DAY+86399;
		rtc_r=rtc_register_ops(dev,&ops);
	}
	if(rtc_r&&rtc_r!=EEXIST){
		r=rtc_r;
		goto fail;
	}
	rtc->rtc_registered=rtc_r==0;
	dev_info(dev,"Allwinner RTC%s with alarm, NVMEM%s",rtc->variant->linear_day?" (linear day)":"",rtc_r==EEXIST?" (secondary clock)":"");
	return 0;
fail:
	sun6i_rtc_cleanup(rtc);
	return r;
}

static int sun6i_rtc_remove(device*dev){
	sun6i_rtc*rtc=dev?dev->data:NULL;
	int r;
	if(!rtc)return 0;
	/* Clock consumers must be removed before their provider. */
	if((r=sun6i_rtc_unregister_clocks(rtc,true))!=0)return r;
	sun6i_rtc_alarm_state(rtc,false);
	if(rtc->irq_registered){
		irq_disable(rtc->irq);
		if((r=irq_unregister_handler(rtc->irq,sun6i_rtc_alarm_irq,rtc))!=0&&r!=ENOENT)return r;
		rtc->irq_registered=false;
	}
	if(rtc->rtc_registered){
		if((r=rtc_unregister(dev))!=0&&r!=ENOENT)return r;
		rtc->rtc_registered=false;
	}
	if(rtc->eeprom.registered&&(r=eeprom_unregister_device(&rtc->eeprom))!=0&&r!=ENOENT)return r;
	if(rtc->bus_clock_on){
		clk_disable_unprepare(rtc->bus);
		rtc->bus_clock_on=false;
	}
	clk_put(rtc->bus),rtc->bus=NULL;
	return 0;
}

static const sun6i_rtc_variant sun6i_a31_rtc_data={.rc_osc_rate=667000,.has_prescaler=true};
static const sun6i_rtc_variant sun8i_a23_rtc_data={.rc_osc_rate=667000,.has_prescaler=true,.has_out_clk=true};
static const sun6i_rtc_variant sun8i_h3_rtc_data={.rc_osc_rate=16000000,.fixed_prescaler=32,.has_prescaler=true,.has_out_clk=true};
static const sun6i_rtc_variant sun8i_r40_rtc_data={.rc_osc_rate=16000000,.fixed_prescaler=512};
static const sun6i_rtc_variant sun8i_v3_rtc_data={.rc_osc_rate=32000,.has_out_clk=true,.has_auto_swt=true};
static const sun6i_rtc_variant sun50i_h6_rtc_data={
	.rc_osc_rate=16000000,
	.fixed_prescaler=32,
	.has_prescaler=true,
	.has_out_clk=true,
	.has_losc_en=true,
	.has_auto_swt=true,
};
static const sun6i_rtc_variant sun50i_h616_rtc_data={
	.rc_osc_rate=16000000,
	.linear_day=true,
	.modern_clock=true,
	.iosc_calibration=true,
	.rtc_single_parent=true,
	.fanout_pll32k=true,
};
static const sun6i_rtc_variant sun50i_r329_rtc_data={
	.rc_osc_rate=16000000,
	.linear_day=true,
	.modern_clock=true,
	.external_oscillator=true,
};
static const sun6i_rtc_variant sun55i_a523_rtc_data={
	.rc_osc_rate=16000000,
	.linear_day=true,
	.modern_clock=true,
	.iosc_calibration=true,
	.external_oscillator=true,
};

static const of_match sun6i_rtc_matches[]={
	{"allwinner,sun6i-a31-rtc",&sun6i_a31_rtc_data},
	{"allwinner,sun8i-a23-rtc",&sun8i_a23_rtc_data},
	{"allwinner,sun8i-h3-rtc",&sun8i_h3_rtc_data},
	{"allwinner,sun8i-r40-rtc",&sun8i_r40_rtc_data},
	{"allwinner,sun8i-v3-rtc",&sun8i_v3_rtc_data},
	{"allwinner,sun50i-h5-rtc",&sun8i_h3_rtc_data},
	{"allwinner,sun50i-h6-rtc",&sun50i_h6_rtc_data},
	{"allwinner,sun50i-h616-rtc",&sun50i_h616_rtc_data},
	{"allwinner,sun55i-a523-rtc",&sun55i_a523_rtc_data},
	{"allwinner,sun50i-r329-rtc",&sun50i_r329_rtc_data},
	{NULL,NULL},
};

static driver sun6i_rtc_driver={
	.id="sun6i-rtc",
	.name="Allwinner sun6i RTC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun6i_rtc),
	.probe=sun6i_rtc_probe,
	.remove=sun6i_rtc_remove,
	.of=(of_match*)sun6i_rtc_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sun6i_rtc_driver);

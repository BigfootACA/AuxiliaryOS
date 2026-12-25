/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Allwinner low-resolution ADC resistor-ladder keys. */

#define TAG "sun4i-lradc-keys"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/power/regulator.h>
#include<kernel/interaction/input/input.h>

#define LRADC_CTRL                         0x00U
#define LRADC_INTC                         0x04U
#define LRADC_INTS                         0x08U
#define LRADC_DATA0                        0x0cU
#define LRADC_FIRST_CONVERT_DELAY(x)       ((uint32_t)(x)<<24)
#define LRADC_LEVEL_COUNT(x)               ((uint32_t)(x)<<8)
#define LRADC_HOLD_ENABLE                  BIT(6)
#define LRADC_SAMPLE_RATE(x)               ((uint32_t)(x)<<2)
#define LRADC_ENABLE                       BIT(0)
#define LRADC_CHAN0_KEYUP                  BIT(4)
#define LRADC_CHAN0_KEYDOWN                BIT(1)
#define LRADC_CHAN0_IRQS                   (LRADC_CHAN0_KEYUP|LRADC_CHAN0_KEYDOWN)
#define LRADC_DATA_MASK                    0x3fU

typedef struct sun4i_lradc_variant{
	uint8_t divisor_numerator;
	uint8_t divisor_denominator;
	bool has_clock_reset;
}sun4i_lradc_variant;

typedef struct sun4i_lradc_key{
	uint32_t voltage_uv;
	uint32_t code;
}sun4i_lradc_key;

typedef struct sun4i_lradc{
	device*dev;
	const sun4i_lradc_variant*variant;
	uint8_t*base;
	sun4i_lradc_key*map;
	unsigned count;
	unsigned current_key;
	uint32_t vref_uv;
	clk*clock;
	reset_control*reset;
	regulator*vref;
	input_dev input;
	unsigned irq;
	bool clock_on;
	bool reset_deasserted;
	bool vref_on;
	bool irq_registered;
	bool input_registered;
	bool stopping;
}sun4i_lradc;

static uint64_t lradc_difference(uint32_t a,uint32_t b){
	return a>b?(uint64_t)a-b:(uint64_t)b-a;
}

static uint32_t lradc_select_key(sun4i_lradc*lradc,uint32_t voltage){
	uint64_t closest=UINT64_MAX,difference;
	uint32_t code=0;
	for(unsigned i=0;i<lradc->count;i++){
		difference=lradc_difference(lradc->map[i].voltage_uv,voltage);
		if(difference<closest){
			closest=difference;
			code=lradc->map[i].code;
		}
	}
	return code;
}

static bool lradc_irq(unsigned irq,void*arg){
	sun4i_lradc*lradc=arg;
	uint32_t status,value,code;
	(void)irq;
	if(!lradc||!lradc->base)return false;
	status=mmio_read32(lradc->base+LRADC_INTS);
	if(!status)return false;
	if(!__atomic_load_n(&lradc->stopping,__ATOMIC_ACQUIRE)){
		if(status&LRADC_CHAN0_KEYUP){
			if(lradc->current_key)
				input_report_key(&lradc->input,lradc->current_key,false);
			lradc->current_key=0;
		}
		if((status&LRADC_CHAN0_KEYDOWN)&&!lradc->current_key){
			value=mmio_read32(lradc->base+LRADC_DATA0)&LRADC_DATA_MASK;
			value=(uint32_t)((uint64_t)value*lradc->vref_uv/LRADC_DATA_MASK);
			code=lradc_select_key(lradc,value);
			if(code){
				lradc->current_key=code;
				input_report_key(&lradc->input,code,true);
			}
		}
		input_sync(&lradc->input);
	}
	mmio_write32(lradc->base+LRADC_INTS,status);
	return true;
}

static int lradc_load_keymap(sun4i_lradc*lradc){
	fdt tree=device_get_fdt(lradc->dev);
	of_node node;
	uint32_t channel,voltage,code;
	int child,r,count=0;
	if(!tree)return ENODEV;
	fdt_for_each_subnode(child,tree,lradc->dev->of.node){
		node=(of_node){.fdt=lradc->dev->of.fdt,.node=child};
		if(of_is_enabled(&node))count++;
	}
	if(!count)return ENODEV;
	if(!(lradc->map=zalloc((size_t)count*sizeof(*lradc->map))))return ENOMEM;
	fdt_for_each_subnode(child,tree,lradc->dev->of.node){
		node=(of_node){.fdt=lradc->dev->of.fdt,.node=child};
		if(!of_is_enabled(&node))continue;
		if((r=of_read_u32(&node,"channel",&channel))!=0)return r;
		if(channel!=0)return EINVAL;
		if((r=of_read_u32(&node,"voltage",&voltage))!=0)return r;
		if((r=of_read_u32(&node,"linux,code",&code))!=0)return r;
		if(!voltage||!code||code>KEY_MAX)return EINVAL;
		for(unsigned i=0;i<lradc->count;i++)
			if(lradc->map[i].voltage_uv==voltage||lradc->map[i].code==code)return EINVAL;
		lradc->map[lradc->count++]=(sun4i_lradc_key){voltage,code};
	}
	return lradc->count==(unsigned)count?0:EINVAL;
}

static void lradc_hardware_disable(sun4i_lradc*lradc){
	if(!lradc)return;
	if(lradc->base){
		mmio_write32(lradc->base+LRADC_INTC,0);
		mmio_write32(
			lradc->base+LRADC_CTRL,
			LRADC_FIRST_CONVERT_DELAY(2)|LRADC_LEVEL_COUNT(1)|
				LRADC_HOLD_ENABLE|LRADC_SAMPLE_RATE(2)
		);
	}
	if(lradc->clock_on)(void)clk_disable_unprepare(lradc->clock);
	lradc->clock_on=false;
	if(lradc->reset_deasserted)(void)reset_control_assert(lradc->reset);
	lradc->reset_deasserted=false;
	if(lradc->vref_on)(void)regulator_disable(lradc->vref);
	lradc->vref_on=false;
}

static int lradc_release(sun4i_lradc*lradc){
	int r;
	if(!lradc)return EINVAL;
	__atomic_store_n(&lradc->stopping,true,__ATOMIC_RELEASE);
	if(lradc->irq_registered){
		irq_disable(lradc->irq);
		r=irq_unregister_handler(lradc->irq,lradc_irq,lradc);
		if(r&&r!=ENOENT)return r;
		lradc->irq_registered=false;
	}
	lradc_hardware_disable(lradc);
	regulator_put(lradc->vref);
	lradc->vref=NULL;
	reset_control_put(lradc->reset);
	lradc->reset=NULL;
	clk_put(lradc->clock);
	lradc->clock=NULL;
	free(lradc->map);
	lradc->map=NULL;
	lradc->count=0;
	return 0;
}

static int lradc_probe(device*dev){
	static bool policy_initialized;
	sun4i_lradc*lradc;
	irq_type irqtype;
	int cleanup,voltage,r;
	if(unlikely(!dev||!(lradc=dev->data)||!dev->res||dev->res->length<LRADC_DATA0+4U||!dev->of.match))return EINVAL;
	lradc->variant=dev->of.match->data;
	if(unlikely(!lradc->variant))return EINVAL;
	__atomic_store_n(&lradc->stopping,false,__ATOMIC_RELEASE);
	lradc->dev=dev;
	lradc->base=(uint8_t*)(uintptr_t)dev->res->base;
	if((r=lradc_load_keymap(lradc))!=0)goto fail;
	errno=0;
	lradc->vref=regulator_get(dev,"vref");
	if(!lradc->vref){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(lradc->variant->has_clock_reset){
		errno=0;
		lradc->clock=clk_get(dev,NULL);
		if(!lradc->clock){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		errno=0;
		lradc->reset=reset_control_get(dev,NULL);
		if(!lradc->reset){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	if((r=regulator_enable(lradc->vref))!=0)goto fail;
	lradc->vref_on=true;
	if(lradc->reset&&(r=reset_control_deassert(lradc->reset))!=0)goto fail;
	lradc->reset_deasserted=lradc->reset!=NULL;
	if(lradc->clock&&(r=clk_prepare_enable(lradc->clock))!=0)goto fail;
	lradc->clock_on=lradc->clock!=NULL;
	voltage=regulator_get_voltage(lradc->vref);
	if(voltage<=0){
		r=voltage?-voltage:EINVAL;
		goto fail;
	}
	lradc->vref_uv=(uint32_t)((uint64_t)(unsigned)voltage*
		lradc->variant->divisor_numerator/
		lradc->variant->divisor_denominator);
	for(unsigned i=0;i<lradc->count;i++)if(lradc->map[i].voltage_uv>=lradc->vref_uv){
		r=ERANGE;
		goto fail;
	}
	memzero(&lradc->input,sizeof(lradc->input));
	lradc->input.name="sun4i-lradc-keys";
	lradc->input.phys="sun4i_lradc/input0";
	lradc->input.dev=dev;
	lradc->input.driver_data=lradc;
	lradc->input.id.bustype=BUS_HOST;
	lradc->input.id.vendor=1;
	lradc->input.id.product=1;
	lradc->input.id.version=0x100;
	lradc->input.kind=INPUT_DEVICE_BUTTONS;
	for(unsigned i=0;i<lradc->count;i++){
		r=input_set_capability(
			&lradc->input,
			EV_KEY,
			lradc->map[i].code
		);
		if(r)goto fail;
	}
	if((r=input_register_device(&lradc->input))!=0)goto fail;
	lradc->input_registered=true;
	if(!policy_initialized){
		r=input_power_policy_init();
		if(r&&r!=EEXIST)goto fail;
		policy_initialized=true;
	}
	if((r=of_irq_get(&dev->of,0,&lradc->irq,&irqtype))!=0)goto fail;
	r=irq_register(
		lradc->irq,
		lradc_irq,
		lradc,
		"sun4i-lradc-keys"
	);
	if(r)goto fail;
	lradc->irq_registered=true;
	if(irqtype!=IRQ_TYPE_NONE&&(r=irq_set_type(lradc->irq,irqtype))!=0)
		goto fail;
	mmio_write32(lradc->base+LRADC_INTS,UINT32_MAX);
	mmio_write32(
		lradc->base+LRADC_CTRL,
		LRADC_FIRST_CONVERT_DELAY(2)|LRADC_LEVEL_COUNT(1)|
		LRADC_HOLD_ENABLE|LRADC_SAMPLE_RATE(0)|LRADC_ENABLE
	);
	mmio_write32(lradc->base+LRADC_INTC,LRADC_CHAN0_IRQS);
	irq_enable(lradc->irq);
	dev_info(
		dev,
		"registered %u LRADC key%s at %u uV reference",
		lradc->count,
		lradc->count==1?"":"s",
		lradc->vref_uv
	);
	return 0;
fail:
	if(lradc->input_registered)(void)input_unregister_device(&lradc->input);
	lradc->input_registered=false;
	cleanup=lradc_release(lradc);
	return cleanup?:r;
}

static int lradc_remove(device*dev){
	sun4i_lradc*lradc=dev?dev->data:NULL;
	int r;
	if(!lradc)return 0;
	__atomic_store_n(&lradc->stopping,true,__ATOMIC_RELEASE);
	if(lradc->irq_registered)irq_disable(lradc->irq);
	if(lradc->input_registered&&(r=input_unregister_device(&lradc->input))!=0){
		__atomic_store_n(&lradc->stopping,false,__ATOMIC_RELEASE);
		if(lradc->irq_registered)irq_enable(lradc->irq);
		return r;
	}
	lradc->input_registered=false;
	return lradc_release(lradc);
}

static const sun4i_lradc_variant lradc_a10={
	.divisor_numerator=2,
	.divisor_denominator=3,
	.has_clock_reset=false,
};
static const sun4i_lradc_variant lradc_a83t={
	.divisor_numerator=3,
	.divisor_denominator=4,
	.has_clock_reset=false,
};
static const sun4i_lradc_variant lradc_r329={
	.divisor_numerator=3,
	.divisor_denominator=4,
	.has_clock_reset=true,
};
static of_match lradc_matches[]={
	{"allwinner,sun4i-a10-lradc-keys",&lradc_a10},
	{"allwinner,sun8i-a83t-r-lradc",&lradc_a83t},
	{"allwinner,suniv-f1c100s-lradc",&lradc_a83t},
	{"allwinner,sun50i-a64-lradc",&lradc_a83t},
	{"allwinner,sun50i-r329-lradc",&lradc_r329},
	{"allwinner,sun50i-h616-lradc",&lradc_r329},
	{"allwinner,sun20i-d1-lradc",&lradc_r329},
	{NULL,NULL},
};

static driver lradc_driver={
	.id="sun4i-lradc-keys",
	.name="Allwinner LRADC keys",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun4i_lradc),
	.probe=lradc_probe,
	.remove=lradc_remove,
	.of=lradc_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};
REGISTER_DRIVER(lradc_driver);

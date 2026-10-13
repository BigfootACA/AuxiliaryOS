/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Rockchip GPIO bank, adapted from Linux drivers/gpio/gpio-rockchip.c.
 */

#define TAG "gpio-rockchip"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include"rockchip-gpio.h"
#include<platform.h>

#define RK_GPIO_V2          0x01000c2bU
#define RK_GPIO_V2_1        0x0101157cU
#define RK_GPIO_V2_2        0x010219c8U

static const rk_gpio_regs rk_gpio_regs_v1={
	.port_dr=0x00,
	.port_ddr=0x04,
	.int_en=0x30,
	.int_mask=0x34,
	.int_type=0x38,
	.int_polarity=0x3c,
	.int_status=0x40,
	.debounce=0x48,
	.port_eoi=0x4c,
	.ext_port=0x50,
};

static const rk_gpio_regs rk_gpio_regs_v2={
	.port_dr=0x00,
	.port_ddr=0x08,
	.int_en=0x10,
	.int_mask=0x18,
	.int_type=0x20,
	.int_polarity=0x28,
	.int_bothedge=0x30,
	.debounce=0x38,
	.dbclk_div_en=0x40,
	.dbclk_div_con=0x48,
	.int_status=0x50,
	.port_eoi=0x60,
	.ext_port=0x70,
	.version_id=0x78,
};

uint32_t rk_gpio_read(rk_gpio*bank,unsigned reg){
	if(!bank->v2)return mmio_read32(bank->base+reg);
	return mmio_read32(bank->base+reg)|
		(mmio_read32(bank->base+reg+4)<<16);
}

void rk_gpio_write(rk_gpio*bank,unsigned reg,uint32_t value){
	if(!bank->v2){
		mmio_write32(bank->base+reg,value);
		return;
	}
	mmio_write32(bank->base+reg,(value&0xffffU)|0xffff0000U);
	mmio_write32(bank->base+reg+4,(value>>16)|0xffff0000U);
}

unsigned rk_gpio_read_bit(rk_gpio*bank,unsigned reg,unsigned bit){
	uint32_t value;
	if(bank->v2){
		value=mmio_read32(bank->base+reg+(bit>=16?4:0));
		return (value>>(bit%16))&1U;
	}
	return (mmio_read32(bank->base+reg)>>bit)&1U;
}

void rk_gpio_write_bit(rk_gpio*bank,unsigned reg,unsigned bit,bool value){
	uint32_t data;
	if(bank->v2){
		unsigned half=bit>=16?4:0;
		bit%=16;
		data=BIT(bit+16)|(value?BIT(bit):0);
		mmio_write32(bank->base+reg+half,data);
		return;
	}
	data=mmio_read32(bank->base+reg);
	data=value?data|BIT(bit):data&~BIT(bit);
	mmio_write32(bank->base+reg,data);
}

static int rk_gpio_get_direction(gpio_chip*chip,unsigned offset){
	rk_gpio*bank=gpiochip_get_data(chip);
	uintn_t flags;
	unsigned output;
	if(unlikely(!bank||offset>=RK_GPIO_LINES))return EINVAL;
	flags=spinlock_lock_irqsave(&bank->lock);
	output=rk_gpio_read_bit(bank,bank->regs->port_ddr,offset);
	spinlock_unlock_irqrestore(&bank->lock,flags);
	return output?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static int rk_gpio_direction_input(gpio_chip*chip,unsigned offset){
	rk_gpio*bank=gpiochip_get_data(chip);
	uintn_t flags;
	if(unlikely(!bank||offset>=RK_GPIO_LINES))return EINVAL;
	flags=spinlock_lock_irqsave(&bank->lock);
	rk_gpio_write_bit(bank,bank->regs->port_ddr,offset,false);
	spinlock_unlock_irqrestore(&bank->lock,flags);
	return 0;
}

static int rk_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	rk_gpio*bank=gpiochip_get_data(chip);
	uintn_t flags;
	if(unlikely(!bank||offset>=RK_GPIO_LINES))return EINVAL;
	flags=spinlock_lock_irqsave(&bank->lock);
	rk_gpio_write_bit(bank,bank->regs->port_dr,offset,value);
	spinlock_unlock_irqrestore(&bank->lock,flags);
	return 0;
}

static int rk_gpio_direction_output(gpio_chip*chip,unsigned offset,bool value){
	rk_gpio*bank=gpiochip_get_data(chip);
	uintn_t flags;
	if(unlikely(!bank||offset>=RK_GPIO_LINES))return EINVAL;
	flags=spinlock_lock_irqsave(&bank->lock);
	rk_gpio_write_bit(bank,bank->regs->port_dr,offset,value);
	rk_gpio_write_bit(bank,bank->regs->port_ddr,offset,true);
	spinlock_unlock_irqrestore(&bank->lock,flags);
	return 0;
}

static int rk_gpio_get(gpio_chip*chip,unsigned offset){
	rk_gpio*bank=gpiochip_get_data(chip);
	if(unlikely(!bank||offset>=RK_GPIO_LINES))return EINVAL;
	return !!(mmio_read32(bank->base+bank->regs->ext_port)&BIT(offset));
}

static int rk_gpio_set_config(gpio_chip*chip,unsigned offset,unsigned flags){
	rk_gpio*bank=gpiochip_get_data(chip);
	enum pin_config_param param;
	unsigned bias=flags&(GPIO_PULL_UP|GPIO_PULL_DOWN|GPIO_BIAS_DISABLED);
	if(unlikely(!bank||offset>=RK_GPIO_LINES))return EINVAL;
	if(!bias)return 0;
	if((bias&(bias-1))!=0)return EINVAL;
	if(!bank->pinctrl||!bank->has_pin_range)return ENOTSUP;
	if(bias&GPIO_PULL_UP)param=PIN_CONFIG_BIAS_PULL_UP;
	else if(bias&GPIO_PULL_DOWN)param=PIN_CONFIG_BIAS_PULL_DOWN;
	else param=PIN_CONFIG_BIAS_DISABLE;
	return pinctrl_pin_config_set(bank->pinctrl,bank->pin_base+offset,param,1);
}

static const gpio_ops rk_gpio_ops={
	.get_direction=rk_gpio_get_direction,
	.direction_input=rk_gpio_direction_input,
	.direction_output=rk_gpio_direction_output,
	.get=rk_gpio_get,
	.set=rk_gpio_set,
	.set_config=rk_gpio_set_config,
};

static void rk_gpio_release(rk_gpio*bank){
	if(!bank)return;
	if(bank->gpio.registered)(void)gpiochip_remove(&bank->gpio);
	rk_gpio_irq_release(bank);
	if(bank->dbclk){
		clk_put(bank->dbclk);
		bank->dbclk=NULL;
	}
	if(bank->pclk){
		clk_disable_unprepare(bank->pclk);
		clk_put(bank->pclk);
		bank->pclk=NULL;
	}
}

static int rk_gpio_get_range(rk_gpio*bank){
	uint32_t local,pin,count;
	fdt tree=of_node_get_fdt(&bank->dev->of);
	char name[16];
	const char*path;
	int node;
	bank->gpio_base=-1;
	if(of_count_u32(&bank->dev->of,"gpio-ranges")<4){
		for(unsigned i=0;i<32;i++){
			snprintf(name,sizeof(name),"gpio%u",i);
			if(
				!(path=fdt_get_alias(tree,name))||
				(node=fdt_path_offset(tree,path))<0
			)continue;
			if(node==bank->dev->of.node){
				bank->pin_base=i*RK_GPIO_LINES;
				bank->gpio_base=(int)bank->pin_base;
				break;
			}
		}
		return 0;
	}
	if(
		of_read_u32_index(&bank->dev->of,"gpio-ranges",1,&local)<0||
		of_read_u32_index(&bank->dev->of,"gpio-ranges",2,&pin)<0||
		of_read_u32_index(&bank->dev->of,"gpio-ranges",3,&count)<0
	)return EINVAL;
	if(local||count<RK_GPIO_LINES||pin>INT_MAX-RK_GPIO_LINES)return EINVAL;
	bank->pin_base=pin;
	bank->gpio_base=(int)pin;
	bank->has_pin_range=true;
	return 0;
}

static int rk_gpio_probe(device*dev){
	rk_gpio*bank;
	device*parent_device;
	uint32_t version;
	int clocks,r;
	if(unlikely(!dev||!(bank=dev->data)||!dev->res||dev->res->length<0x7c))
		return ENODEV;
	memzero(bank,sizeof(*bank));
	bank->dev=dev;
	bank->base=(uint8_t*)(uintptr_t)dev->res->base;
	spinlock_init(&bank->lock);
	version=mmio_read32(bank->base+rk_gpio_regs_v2.version_id);
	switch(version){
		case 0:
			bank->regs=&rk_gpio_regs_v1;
		break;
		case RK_GPIO_V2:
		case RK_GPIO_V2_1:
		case RK_GPIO_V2_2:
			bank->regs=&rk_gpio_regs_v2;
			bank->v2=true;
		break;
		default:return ENODEV;
	}
	if((r=rk_gpio_get_range(bank))!=0)return r;
	if(unlikely(!(bank->pclk=clk_get_index(dev,0))))return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(bank->pclk))!=0)goto fail;
	clocks=of_count_phandle_with_args(&dev->of,"clocks","#clock-cells");
	if(clocks<0){
		r=-clocks;
		goto fail;
	}
	if(clocks>1&&!(bank->dbclk=clk_get_index(dev,1))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(dev->parent)bank->pinctrl=pinctrl_find_by_device(dev->parent);
	if(!bank->pinctrl){
		int parent=fdt_parent_offset(of_node_get_fdt(&dev->of),dev->of.node);
		parent_device=parent>=0?device_find_by_node(of_node_get_fdt(&dev->of),parent):NULL;
		if(parent_device)bank->pinctrl=pinctrl_find_by_device(parent_device);
		errno=0;
	}
	if((r=rk_gpio_irq_setup(bank))!=0)goto fail;
	bank->gpio=(gpio_chip){
		.label=dev->id,
		.dev=dev,
		.ops=&rk_gpio_ops,
		.driver_data=bank,
		.ngpio=RK_GPIO_LINES,
		.base=bank->gpio_base,
	};
	if((r=gpiochip_add(&bank->gpio))!=0)goto fail;
	dev_info(
		dev,"Rockchip GPIO %s bank %u on IRQ %u",
		bank->v2?"v2":"v1",bank->pin_base/RK_GPIO_LINES,bank->parent_irq
	);
	return 0;
fail:
	rk_gpio_release(bank);
	return r;
}

static const of_match rk_gpio_of_match[]={
	{"rockchip,gpio-bank",NULL},
	{"rockchip,rk3188-gpio-bank0",NULL},
	{NULL,NULL},
};

static driver rk_gpio_driver={
	.id="rockchip-gpio",
	.name="Rockchip GPIO bank",
	.type=DRIVER_INTC,
	.data_size=sizeof(rk_gpio),
	.probe=rk_gpio_probe,
	.of=(of_match*)rk_gpio_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rk_gpio_driver);

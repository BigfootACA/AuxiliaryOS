/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/gpio.h>
#include<platform.h>

#define PL061_DATA(line) (BIT(line)<<2)
#define PL061_DIR  0x400
#define PL061_IE   0x410
#define PL061_IC   0x41c

struct pl061_data{
	uint8_t*base;
	spinlock lock;
	gpio_chip chip;
	clk*clock;
};

static int pl061_get_direction(gpio_chip*chip,unsigned offset){
	struct pl061_data*d=gpiochip_get_data(chip);
	uint32_t dir;
	uintn_t flags;
	if(unlikely(!d||offset>=8))return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	dir=mmio_read32(d->base+PL061_DIR);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return dir&BIT(offset)?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static int pl061_direction_input(gpio_chip*chip,unsigned offset){
	struct pl061_data*d=gpiochip_get_data(chip);
	uint32_t dir;
	uintn_t flags;
	if(unlikely(!d||offset>=8))return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	dir=mmio_read32(d->base+PL061_DIR)&~BIT(offset);
	mmio_write32(d->base+PL061_DIR,dir);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

static int pl061_direction_output(gpio_chip*chip,unsigned offset,bool value){
	struct pl061_data*d=gpiochip_get_data(chip);
	uint32_t dir;
	uintn_t flags;
	if(unlikely(!d||offset>=8))return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	mmio_write32(d->base+PL061_DATA(offset),value?BIT(offset):0);
	dir=mmio_read32(d->base+PL061_DIR)|BIT(offset);
	mmio_write32(d->base+PL061_DIR,dir);
	/* PL061 ignores data written while the line is still configured as input. */
	mmio_write32(d->base+PL061_DATA(offset),value?BIT(offset):0);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

static int pl061_get(gpio_chip*chip,unsigned offset){
	struct pl061_data*d=gpiochip_get_data(chip);
	uint32_t value;
	uintn_t flags;
	if(unlikely(!d||offset>=8))return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	value=mmio_read32(d->base+PL061_DATA(offset));
	spinlock_unlock_irqrestore(&d->lock,flags);
	return !!(value&BIT(offset));
}

static int pl061_set(gpio_chip*chip,unsigned offset,bool value){
	struct pl061_data*d=gpiochip_get_data(chip);
	uintn_t flags;
	if(unlikely(!d||offset>=8))return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	mmio_write32(d->base+PL061_DATA(offset),value?BIT(offset):0);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

static int pl061_set_config(gpio_chip*chip,unsigned offset,unsigned flags){
	(void)chip;
	(void)offset;
	return flags&(GPIO_PULL_UP|GPIO_PULL_DOWN|GPIO_BIAS_DISABLED)?ENOTSUP:0;
}

static const gpio_ops pl061_gpio_ops={
	.get_direction=pl061_get_direction,
	.direction_input=pl061_direction_input,
	.direction_output=pl061_direction_output,
	.get=pl061_get,
	.set=pl061_set,
	.set_config=pl061_set_config,
};

static int pl061_probe(device*dev){
	struct pl061_data*d;
	int r;
	if(unlikely(!dev||!dev->driver||!(d=dev->data)))return EINVAL;
	if(unlikely(!dev->res))return ENODEV;
	if(unlikely(dev->res->length<0x1000))return ERANGE;
	if(unlikely(!(d->clock=clk_get(dev,"apb_pclk"))))return errno?:EPROBE_DEFER;
	if(unlikely((r=clk_prepare_enable(d->clock))!=0)){
		clk_put(d->clock);
		d->clock=NULL;
		return r;
	}
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	spinlock_init(&d->lock);
	mmio_write32(d->base+PL061_IE,0);
	mmio_write32(d->base+PL061_IC,0xff);
	d->chip=(gpio_chip){
		.label=dev->id,
		.dev=dev,
		.ops=&pl061_gpio_ops,
		.driver_data=d,
		.ngpio=8,
		.base=-1,
	};
	if(unlikely((r=gpiochip_add(&d->chip))!=0)){
		clk_disable_unprepare(d->clock);
		clk_put(d->clock);
		d->clock=NULL;
		return r;
	}
	dev_info(dev,"ARM PL061 GPIO at 0x%"FMT_H64,dev->res->real);
	return 0;
}

static of_match pl061_of_match[]={
	{"arm,pl061",NULL},
	{NULL,NULL},
};

static driver pl061_driver={
	.id="arm-pl061",
	.name="ARM PrimeCell PL061 GPIO",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(struct pl061_data),
	.probe=pl061_probe,
	.of=pl061_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(pl061_driver);

/* Broadcom BCM2835/BCM2711 GPIO and pin control provider. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<platform.h>

#define BCM2835_GPFSEL0   0x00
#define BCM2835_GPSET0    0x1c
#define BCM2835_GPCLR0    0x28
#define BCM2835_GPLEV0    0x34
#define BCM2835_GPPUD     0x94
#define BCM2835_GPPUDCLK0 0x98
#define BCM2711_GPPUPPDN0 0xe4

#define BCM2835_FSEL_INPUT  0
#define BCM2835_FSEL_OUTPUT 1
#define BCM2835_FSEL_ALT5   2
#define BCM2835_FSEL_ALT4   3
#define BCM2835_FSEL_ALT0   4
#define BCM2835_FSEL_ALT1   5
#define BCM2835_FSEL_ALT2   6
#define BCM2835_FSEL_ALT3   7

struct bcm2835_pinctrl_variant{
	unsigned ngpio;
	bool bcm2711_pulls;
};

struct bcm2835_pinctrl_data{
	uint8_t*base;
	const struct bcm2835_pinctrl_variant*variant;
	spinlock lock;
	gpio_chip chip;
	pinctrl_dev*pctldev;
	pinctrl_desc desc;
};

static const struct bcm2835_pinctrl_variant bcm2835_variant={54,false};
static const struct bcm2835_pinctrl_variant bcm2711_variant={58,true};

static uint32_t gpio_read(struct bcm2835_pinctrl_data*d,unsigned offset){
	return mmio_read32(d->base+offset);
}
static void gpio_write(struct bcm2835_pinctrl_data*d,unsigned offset,uint32_t v){
	mmio_write32(d->base+offset,v);
}

static unsigned gpio_function(struct bcm2835_pinctrl_data*d,unsigned pin){
	unsigned shift=(pin%10)*3;
	return (gpio_read(d,BCM2835_GPFSEL0+(pin/10)*4)>>shift)&7;
}

static int gpio_set_function(struct bcm2835_pinctrl_data*d,unsigned pin,unsigned func){
	uint32_t value;
	unsigned shift;
	if(!d||!d->variant||pin>=d->variant->ngpio||func>7)return EINVAL;
	shift=(pin%10)*3;
	value=gpio_read(d,BCM2835_GPFSEL0+(pin/10)*4);
	value=(value&~(7U<<shift))|(func<<shift);
	gpio_write(d,BCM2835_GPFSEL0+(pin/10)*4,value);
	return 0;
}

static int gpio_set_pull(struct bcm2835_pinctrl_data*d,unsigned pin,unsigned pull){
	uint32_t value;
	unsigned shift;
	if(!d||!d->variant||pin>=d->variant->ngpio||pull>2)return EINVAL;
	if(d->variant->bcm2711_pulls){
		shift=(pin%16)*2;
		value=gpio_read(d,BCM2711_GPPUPPDN0+(pin/16)*4);
		/* BCM2711 encodes pull-up/down opposite to the legacy GPPUD value. */
		pull=pull==1?2:pull==2?1:0;
		value=(value&~(3U<<shift))|(pull<<shift);
		gpio_write(d,BCM2711_GPPUPPDN0+(pin/16)*4,value);
		return 0;
	}
	gpio_write(d,BCM2835_GPPUD,pull);
	for(unsigned i=0;i<150;i++)cpu_relax();
	gpio_write(d,BCM2835_GPPUDCLK0+(pin/32)*4,BIT(pin%32));
	for(unsigned i=0;i<150;i++)cpu_relax();
	gpio_write(d,BCM2835_GPPUD,0);
	gpio_write(d,BCM2835_GPPUDCLK0+(pin/32)*4,0);
	return 0;
}

static int bcm_gpio_direction(gpio_chip*chip,unsigned offset){
	struct bcm2835_pinctrl_data*d=gpiochip_get_data(chip);
	uintn_t flags;
	unsigned function;
	if(!d||offset>=chip->ngpio)return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	function=gpio_function(d,offset);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return function==BCM2835_FSEL_OUTPUT?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static int bcm_gpio_input(gpio_chip*chip,unsigned offset){
	struct bcm2835_pinctrl_data*d=gpiochip_get_data(chip);
	uintn_t flags;
	int r;
	if(!d||offset>=chip->ngpio)return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	r=gpio_set_function(d,offset,BCM2835_FSEL_INPUT);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return r;
}

static int bcm_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	struct bcm2835_pinctrl_data*d=gpiochip_get_data(chip);
	if(!d||offset>=chip->ngpio)return EINVAL;
	gpio_write(d,(value?BCM2835_GPSET0:BCM2835_GPCLR0)+(offset/32)*4,BIT(offset%32));
	return 0;
}

static int bcm_gpio_output(gpio_chip*chip,unsigned offset,bool value){
	struct bcm2835_pinctrl_data*d=gpiochip_get_data(chip);
	uintn_t flags;
	int r;
	if(!d||offset>=chip->ngpio)return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	bcm_gpio_set(chip,offset,value);
	r=gpio_set_function(d,offset,BCM2835_FSEL_OUTPUT);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return r;
}

static int bcm_gpio_get(gpio_chip*chip,unsigned offset){
	struct bcm2835_pinctrl_data*d=gpiochip_get_data(chip);
	if(!d||offset>=chip->ngpio)return EINVAL;
	return !!(gpio_read(d,BCM2835_GPLEV0+(offset/32)*4)&BIT(offset%32));
}

static int bcm_gpio_config(gpio_chip*chip,unsigned offset,unsigned flags){
	struct bcm2835_pinctrl_data*d=gpiochip_get_data(chip);
	uintn_t irqflags;
	unsigned pull=0;
	int r;
	if(!d||offset>=chip->ngpio)return EINVAL;
	if(flags&GPIO_PULL_UP)pull=2;
	else if(flags&GPIO_PULL_DOWN)pull=1;
	else if(!(flags&GPIO_BIAS_DISABLED))return ENOTSUP;
	irqflags=spinlock_lock_irqsave(&d->lock);
	r=gpio_set_pull(d,offset,pull);
	spinlock_unlock_irqrestore(&d->lock,irqflags);
	return r;
}

static const gpio_ops bcm_gpio_ops={
	.get_direction=bcm_gpio_direction,
	.direction_input=bcm_gpio_input,
	.direction_output=bcm_gpio_output,
	.get=bcm_gpio_get,
	.set=bcm_gpio_set,
	.set_config=bcm_gpio_config,
};

static int parse_gpio_name(const char*name,unsigned*pin){
	char*end;
	unsigned long value;
	if(!name||strncmp(name,"gpio",4)!=0||!name[4])return EINVAL;
	value=strtoul(name+4,&end,10);
	if(*end||value>UINT_MAX)return EINVAL;
	*pin=(unsigned)value;
	return 0;
}

static int parse_function_name(const char*name,unsigned*function){
	static const struct{
		const char*name;
		unsigned value;
	}functions[]={
		{"input",BCM2835_FSEL_INPUT},{"output",BCM2835_FSEL_OUTPUT},
		{"alt0",BCM2835_FSEL_ALT0},{"alt1",BCM2835_FSEL_ALT1},
		{"alt2",BCM2835_FSEL_ALT2},{"alt3",BCM2835_FSEL_ALT3},
		{"alt4",BCM2835_FSEL_ALT4},{"alt5",BCM2835_FSEL_ALT5},
	};
	for(unsigned i=0;i<ARRAYLEN(functions);i++)if(strcmp(name,functions[i].name)==0){
		*function=functions[i].value;
		return 0;
	}
	return EINVAL;
}

static int apply_legacy_state(struct bcm2835_pinctrl_data*d,of_node*node){
	uint32_t function,pin,pull=0;
	int pins,pulls,r;
	pins=of_count_u32(node,"brcm,pins");
	if(pins<0)return ENOENT;
	if(of_read_u32(node,"brcm,function",&function)<0||function>7)return EINVAL;
	pulls=of_count_u32(node,"brcm,pull");
	for(int i=0;i<pins;i++){
		if(of_read_u32_index(node,"brcm,pins",i,&pin)<0||pin>=d->variant->ngpio)
			return EINVAL;
		if((r=gpio_set_function(d,pin,function))!=0)return r;
		if(pulls>=0){
			if(of_read_u32_index(node,"brcm,pull",MIN(i,pulls-1),&pull)<0)
				return EINVAL;
			if((r=gpio_set_pull(d,pin,pull))!=0)return r;
		}
	}
	return 0;
}

static int apply_generic_state(struct bcm2835_pinctrl_data*d,of_node*node){
	char*name,*function_name;
	unsigned function,pin,pull=UINT_MAX;
	int count,r;
	count=of_count_string(node,"pins");
	if(count<0)return ENOENT;
	if(!(function_name=of_read_string(node,"function",NULL)))return EINVAL;
	r=parse_function_name(function_name,&function);
	free(function_name);
	if(r)return r;
	if(of_count_u8(node,"bias-disable")>=0)pull=0;
	else if(of_count_u8(node,"bias-pull-down")>=0)pull=1;
	else if(of_count_u8(node,"bias-pull-up")>=0)pull=2;
	for(int i=0;i<count;i++){
		if(!(name=of_read_string_index(node,"pins",i,NULL)))return EINVAL;
		r=parse_gpio_name(name,&pin);
		free(name);
		if(r||pin>=d->variant->ngpio)return EINVAL;
		if((r=gpio_set_function(d,pin,function))!=0)return r;
		if(pull!=UINT_MAX&&(r=gpio_set_pull(d,pin,pull))!=0)return r;
	}
	return 0;
}

static int bcm_pinctrl_dt_apply(pinctrl_dev*pctldev,of_node*node){
	struct bcm2835_pinctrl_data*d=pinctrl_get_drvdata(pctldev);
	fdt tree;
	uintn_t flags;
	int child,r;
	if(!d||!node||(tree=of_node_get_fdt(node))==NULL)return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	r=apply_legacy_state(d,node);
	if(r==ENOENT)r=apply_generic_state(d,node);
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(r!=ENOENT)return r;
	if((child=fdt_first_subnode(tree,node->node))<0)return EINVAL;
	do{
		of_node state={.fdt=node->fdt,.node=child};
		flags=spinlock_lock_irqsave(&d->lock);
		r=apply_legacy_state(d,&state);
		if(r==ENOENT)r=apply_generic_state(d,&state);
		spinlock_unlock_irqrestore(&d->lock,flags);
		if(r!=0&&r!=ENOENT)return r;
	}while((child=fdt_next_subnode(tree,child))>=0);
	return 0;
}

static const pinctrl_ops bcm_pinctrl_ops={.dt_node_apply=bcm_pinctrl_dt_apply};

static int bcm_pinctrl_probe(device*dev){
	struct bcm2835_pinctrl_data*d;
	int r;
	if(!dev||!dev->data||!dev->res||!dev->of.match)return EINVAL;
	d=dev->data;
	if(dev->res->next||dev->res->length<0xb4)return ERANGE;
	d->variant=dev->of.match->data;
	if(!d->variant)return EINVAL;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	spinlock_init(&d->lock);
	d->chip=(gpio_chip){
		.label=dev->id,
		.dev=dev,
		.ops=&bcm_gpio_ops,
		.driver_data=d,
		.ngpio=d->variant->ngpio,
		.base=-1,
	};
	if((r=gpiochip_add(&d->chip))!=0)return r;
	d->desc=(pinctrl_desc){.name=dev->id,.ops=&bcm_pinctrl_ops};
	if(!(d->pctldev=pinctrl_register(&d->desc,dev,d))){
		r=errno?:EIO;
		gpiochip_remove(&d->chip);
		return r;
	}
	if((r=gpiochip_apply_hogs(&d->chip))!=0)return r;
	dev_info(dev,"Broadcom GPIO/pinctrl at 0x%"FMT_H64" (%u GPIOs)",dev->res->real,d->variant->ngpio);
	return 0;
}

static of_match bcm_pinctrl_of_match[]={
	{"brcm,bcm2711-gpio",&bcm2711_variant},
	{"brcm,bcm7211-gpio",&bcm2711_variant},
	{"brcm,bcm2835-gpio",&bcm2835_variant},
	{NULL,NULL},
};

static driver bcm_pinctrl_driver={
	.id="bcm2835-pinctrl",
	.name="Broadcom BCM2835/2711 GPIO and pin control",
	.type=DRIVER_PINCTRL,
	.data_size=sizeof(struct bcm2835_pinctrl_data),
	.probe=bcm_pinctrl_probe,
	.of=bcm_pinctrl_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(bcm_pinctrl_driver);

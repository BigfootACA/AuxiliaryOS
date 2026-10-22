/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Virtual GPIO and pin control provider
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>

#define VIRTUAL_MAX_PINS 64
#define VIRTUAL_MAX_GROUPS 8
#define VIRTUAL_MAX_FUNCTIONS 8

struct virtual_pin{
	bool value;
	bool output;
	bool requested;
	enum pin_config_param config;
	uint32_t argument;
	unsigned function;
};

struct virtual_pinctrl_data{
	gpio_chip chip;
	pinctrl_dev*pctldev;
	pinctrl_desc desc;
	pinctrl_pin_desc pins[VIRTUAL_MAX_PINS];
	char names[VIRTUAL_MAX_PINS][16];
	struct virtual_pin state[VIRTUAL_MAX_PINS];
	unsigned groups[VIRTUAL_MAX_GROUPS];
	const char*group_names[VIRTUAL_MAX_GROUPS];
	const char*function_names[VIRTUAL_MAX_FUNCTIONS];
	unsigned ngroups;
	unsigned nfunctions;
};

static int virtual_gpio_request(gpio_chip*chip,unsigned offset){
	struct virtual_pinctrl_data*d=gpiochip_get_data(chip);
	if(unlikely(!d||offset>=chip->ngpio))return EINVAL;
	if(d->state[offset].requested)return EBUSY;
	d->state[offset].requested=true;
	return 0;
}

static void virtual_gpio_free(gpio_chip*chip,unsigned offset){
	struct virtual_pinctrl_data*d=gpiochip_get_data(chip);
	if(d&&offset<chip->ngpio)d->state[offset].requested=false;
}

static int virtual_gpio_direction(gpio_chip*chip,unsigned offset){
	struct virtual_pinctrl_data*d=gpiochip_get_data(chip);
	if(unlikely(!d||offset>=chip->ngpio))return EINVAL;
	return d->state[offset].output?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static int virtual_gpio_input(gpio_chip*chip,unsigned offset){
	struct virtual_pinctrl_data*d=gpiochip_get_data(chip);
	if(unlikely(!d||offset>=chip->ngpio))return EINVAL;
	d->state[offset].output=false;
	return 0;
}

static int virtual_gpio_output(gpio_chip*chip,unsigned offset,bool value){
	struct virtual_pinctrl_data*d=gpiochip_get_data(chip);
	if(unlikely(!d||offset>=chip->ngpio))return EINVAL;
	d->state[offset].value=value,d->state[offset].output=true;
	return 0;
}

static int virtual_gpio_get(gpio_chip*chip,unsigned offset){
	struct virtual_pinctrl_data*d=gpiochip_get_data(chip);
	if(unlikely(!d||offset>=chip->ngpio))return EINVAL;
	return d->state[offset].value?1:0;
}

static int virtual_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	struct virtual_pinctrl_data*d=gpiochip_get_data(chip);
	if(unlikely(!d||offset>=chip->ngpio))return EINVAL;
	d->state[offset].value=value;
	return 0;
}

static int virtual_gpio_config(gpio_chip*chip,unsigned offset,unsigned flags){
	struct virtual_pinctrl_data*d=gpiochip_get_data(chip);
	if(unlikely(!d||offset>=chip->ngpio))return EINVAL;
	if(flags&GPIO_PULL_UP)d->state[offset].config=PIN_CONFIG_BIAS_PULL_UP;
	else if(flags&GPIO_PULL_DOWN)d->state[offset].config=PIN_CONFIG_BIAS_PULL_DOWN;
	else d->state[offset].config=PIN_CONFIG_BIAS_DISABLE;
	return 0;
}

static const gpio_ops virtual_gpio_ops={
	.request=virtual_gpio_request,
	.free=virtual_gpio_free,
	.get_direction=virtual_gpio_direction,
	.direction_input=virtual_gpio_input,
	.direction_output=virtual_gpio_output,
	.get=virtual_gpio_get,
	.set=virtual_gpio_set,
	.set_config=virtual_gpio_config,
};

static int virtual_groups_count(pinctrl_dev*p){
	struct virtual_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d?(int)d->ngroups:EINVAL;
}

static const char*virtual_group_name(pinctrl_dev*p,unsigned selector){
	struct virtual_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d&&selector<d->ngroups?d->group_names[selector]:NULL;
}

static int virtual_group_pins(pinctrl_dev*p,unsigned selector,const unsigned**pins,unsigned*num){
	struct virtual_pinctrl_data*d=pinctrl_get_drvdata(p);
	if(unlikely(!d||selector>=d->ngroups||!pins||!num))return EINVAL;
	*pins=&d->groups[selector],*num=1;
	return 0;
}

static int virtual_functions_count(pinctrl_dev*p){
	struct virtual_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d?(int)d->nfunctions:EINVAL;
}

static const char*virtual_function_name(pinctrl_dev*p,unsigned selector){
	struct virtual_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d&&selector<d->nfunctions?d->function_names[selector]:NULL;
}

static int virtual_function_groups(pinctrl_dev*p,unsigned selector,const char*const**groups,unsigned*num){
	struct virtual_pinctrl_data*d=pinctrl_get_drvdata(p);
	if(unlikely(!d||selector>=d->nfunctions||!groups||!num))return EINVAL;
	*groups=d->group_names,*num=d->ngroups;
	return 0;
}

static int virtual_set_mux(pinctrl_dev*p,unsigned function,unsigned group){
	struct virtual_pinctrl_data*d=pinctrl_get_drvdata(p);
	if(unlikely(!d||function>=d->nfunctions||group>=d->ngroups))return EINVAL;
	d->state[d->groups[group]].function=function;
	return 0;
}

static int virtual_pin_config(pinctrl_dev*p,unsigned pin,enum pin_config_param param,uint32_t argument){
	struct virtual_pinctrl_data*d=pinctrl_get_drvdata(p);
	if(unlikely(!d||pin>=d->chip.ngpio))return EINVAL;
	d->state[pin].config=param,d->state[pin].argument=argument;
	if(param==PIN_CONFIG_INPUT_ENABLE)d->state[pin].output=false;
	if(param==PIN_CONFIG_OUTPUT_ENABLE)d->state[pin].output=true;
	if(param==PIN_CONFIG_OUTPUT)d->state[pin].value=!!argument,d->state[pin].output=true;
	return 0;
}

static const pinctrl_ops virtual_pinctrl_ops={
	.get_groups_count=virtual_groups_count,
	.get_group_name=virtual_group_name,
	.get_group_pins=virtual_group_pins,
	.get_functions_count=virtual_functions_count,
	.get_function_name=virtual_function_name,
	.get_function_groups=virtual_function_groups,
	.set_mux=virtual_set_mux,
	.pin_config_set=virtual_pin_config,
};

static int virtual_probe(device*dev){
	struct virtual_pinctrl_data*d;
	uint32_t count=16;
	unsigned i;
	if(unlikely(!dev||!(d=dev->data)))return EINVAL;
	if(of_read_u32(&dev->of,"ngpios",&count))count=16;
	if(!count||count>VIRTUAL_MAX_PINS)return ERANGE;
	d->ngroups=MIN(count,VIRTUAL_MAX_GROUPS);
	d->nfunctions=2;
	d->function_names[0]="gpio",d->function_names[1]="alternate";
	for(i=0;i<count;i++){
		snprintf(d->names[i],sizeof(d->names[i]),"pin%u",i);
		d->pins[i]=(pinctrl_pin_desc){.number=i,.name=d->names[i]};
		if(i<d->ngroups)d->groups[i]=i,d->group_names[i]=d->names[i];
	}
	d->chip=(gpio_chip){
		.label=dev->id,
		.dev=dev,
		.ops=&virtual_gpio_ops,
		.driver_data=d,
		.ngpio=count,
		.base=-1,
	};
	if(gpiochip_add(&d->chip))return errno?:EIO;
	d->desc=(pinctrl_desc){
		.name=dev->id,
		.pins=d->pins,
		.npins=count,
		.ops=&virtual_pinctrl_ops,
	};
	if(!(d->pctldev=pinctrl_register(&d->desc,dev,d))){
		int r=errno?:EIO;
		gpiochip_remove(&d->chip);
		return r;
	}
	return 0;
}

static of_match virtual_pinctrl_of_match[]={
	{"bigfoot,virtual-gpio-pinctrl",NULL},
	{"gpio-pinctrl-virtual",NULL},
	{NULL,NULL},
};

static driver virtual_driver={
	.id="gpio-pinctrl-virtual",
	.name="Virtual GPIO and Pin Controller",
	.type=DRIVER_PINCTRL,
	.data_size=sizeof(struct virtual_pinctrl_data),
	.probe=virtual_probe,
	.of=virtual_pinctrl_of_match,
};

REGISTER_DRIVER(virtual_driver);

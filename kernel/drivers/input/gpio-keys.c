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
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/task.h>
#include<kernel/gpio.h>
#include<kernel/input.h>
#include<platform.h>

#define GPIO_KEYS_MAX 16
#define GPIO_KEYS_POLL_MS 10
#define GPIO_KEYS_DEBOUNCE_MS 20

struct gpio_key{
	device consumer;
	gpio_desc*gpio;
	const char*label;
	unsigned code;
	unsigned debounce;
	unsigned elapsed;
	bool state;
	bool sample;
};

struct gpio_keys_data{
	input_dev input;
	struct gpio_key keys[GPIO_KEYS_MAX];
	unsigned count;
};

static int gpio_keys_worker(void*arg){
	struct gpio_keys_data*d=arg;
	struct gpio_key*key;
	unsigned i;
	int value;
	while(true){
		task_msleep(GPIO_KEYS_POLL_MS);
		for(i=0;i<d->count;i++){
			key=&d->keys[i];
			value=gpiod_get_value(key->gpio);
			if(value<0||value>1)continue;
			if(!!value!=key->sample){
				key->sample=!!value,key->elapsed=0;
				continue;
			}
			if(key->state==key->sample)continue;
			key->elapsed+=GPIO_KEYS_POLL_MS;
			if(key->elapsed<key->debounce)continue;
			key->state=key->sample;
			input_report_key(&d->input,key->code,key->state);
			input_sync(&d->input);
		}
	}
	return 0;
}

static int gpio_keys_add(device*dev,struct gpio_keys_data*d,fdt tree,int node){
	struct gpio_key*key;
	uint32_t code,debounce=GPIO_KEYS_DEBOUNCE_MS;
	int r,value;
	if(d->count>=GPIO_KEYS_MAX)return ENOSPC;
	key=&d->keys[d->count];
	key->consumer.of=(of_node){.fdt=dev->of.fdt,.node=node};
	key->consumer.parent=dev;
	key->label=fdt_getprop(tree,node,"label",NULL);
	if(!key->label)key->label=fdt_get_name(tree,node,NULL);
	if(unlikely(!key->label||of_read_u32(&key->consumer.of,"linux,code",&code)))return EINVAL;
	of_read_u32(&key->consumer.of,"debounce-interval",&debounce);
	if(unlikely(!(key->gpio=gpiod_get(&key->consumer,NULL,0))))return errno?:EINVAL;
	if(unlikely((r=gpiod_request(key->gpio,key->label))!=0))goto fail;
	if(unlikely((r=gpiod_direction_input(key->gpio))!=0))goto fail;
	value=gpiod_get_value(key->gpio);
	if(unlikely(value<0||value>1)){r=EIO;goto fail;}
	key->code=code,key->debounce=debounce?:GPIO_KEYS_POLL_MS;
	key->state=key->sample=!!value;
	if(unlikely((r=input_set_capability(&d->input,EV_KEY,key->code))!=0))goto fail;
	d->count++;
	return 0;
	fail:gpiod_put(key->gpio),key->gpio=NULL;
	return r;
}

static void gpio_keys_release(struct gpio_keys_data*d){
	while(d->count){
		d->count--;
		gpiod_put(d->keys[d->count].gpio);
		d->keys[d->count].gpio=NULL;
	}
}

static int gpio_keys_probe(device*dev){
	static bool policy_initialized;
	struct gpio_keys_data*d;
	task*worker;
	fdt tree;
	int child,r;
	if(unlikely(!dev||!dev->driver||!(d=dev->data)))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(&dev->of))))return ENODEV;
	child=fdt_first_subnode(tree,dev->of.node);
	if(child<0)return ENODEV;
	d->input=(input_dev){
		.name="gpio-keys",
		.dev=dev,
		.driver_data=d,
		.id={.bustype=BUS_HOST},
		.kind=INPUT_DEVICE_BUTTONS,
	};
	do{
		of_node node={.fdt=dev->of.fdt,.node=child};
		if(!of_is_enabled(&node))continue;
		if(unlikely((r=gpio_keys_add(dev,d,tree,child))!=0)){
			gpio_keys_release(d);
			return r;
		}
	}while((child=fdt_next_subnode(tree,child))>=0);
	if(!d->count)return ENODEV;
	if(unlikely((r=input_register_device(&d->input))!=0)){
		gpio_keys_release(d);
		return r;
	}
	if(!policy_initialized){
		r=input_power_policy_init();
		if(r&&r!=EEXIST){
			input_unregister_device(&d->input),gpio_keys_release(d);
			return r;
		}
		policy_initialized=true;
	}
	if(unlikely(!(worker=task_create_kernel("gpio-keys",gpio_keys_worker,d)))){
		r=errno?:ENOMEM;
		input_unregister_device(&d->input),gpio_keys_release(d);
		return r;
	}
	if(unlikely((r=task_start(worker))!=0)){
		task_free(worker);
		input_unregister_device(&d->input),gpio_keys_release(d);
		return r;
	}
	dev_info(dev,"registered %u GPIO key%s",d->count,d->count==1?"":"s");
	return 0;
}

static of_match gpio_keys_of_match[]={
	{"gpio-keys",NULL},
	{NULL,NULL},
};

static driver gpio_keys_driver={
	.id="gpio-keys",
	.name="GPIO Keys",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(struct gpio_keys_data),
	.probe=gpio_keys_probe,
	.of=gpio_keys_of_match,
};

REGISTER_DRIVER(gpio_keys_driver);

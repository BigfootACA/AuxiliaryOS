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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/connections/gpio.h>
#include<kernel/interaction/input/input.h>
#include<platform.h>

#define GPIO_KEYS_MAX 16
#define GPIO_KEYS_POLL_MS 10
#define GPIO_KEYS_DEBOUNCE_MS 20
#define GPIO_KEYS_REPEAT_DELAY_MS 250
#define GPIO_KEYS_REPEAT_PERIOD_MS 33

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
	task*worker;
	bool autorepeat;
	bool stopping;
	bool input_registered;
};

static int gpio_keys_worker(void*arg){
	struct gpio_keys_data*d=arg;
	struct gpio_key*key;
	unsigned i;
	int value;
	while(!__atomic_load_n(&d->stopping,__ATOMIC_ACQUIRE)){
		task_msleep(GPIO_KEYS_POLL_MS);
		if(__atomic_load_n(&d->stopping,__ATOMIC_ACQUIRE))break;
		for(i=0;i<d->count;i++){
			key=&d->keys[i];
			value=gpiod_get_value(key->gpio);
			if(value<0||value>1)continue;
			if(!!value!=key->sample){
				key->sample=!!value;
				key->elapsed=0;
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

static int gpio_keys_stop(struct gpio_keys_data*d){
	int r;
	if(!d||!d->worker)return 0;
	__atomic_store_n(&d->stopping,true,__ATOMIC_RELEASE);
	(void)task_wake(d->worker);
	do{
		r=task_join(d->worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	d->worker=NULL;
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
	if(unlikely(value<0||value>1)){
		r=EIO;
		goto fail;
	}
	key->code=code;
	key->debounce=debounce?:GPIO_KEYS_POLL_MS;
	key->state=key->sample=!!value;
	if(unlikely((r=input_set_capability(&d->input,EV_KEY,key->code))!=0))goto fail;
	d->count++;
	return 0;
fail:
	gpiod_put(key->gpio);
	key->gpio=NULL;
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
		.id={
			.bustype=BUS_HOST,
		},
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
	d->autorepeat=fdt_getprop(tree,dev->of.node,"autorepeat",NULL)!=NULL;
	if(d->autorepeat){
		if((r=input_set_capability(&d->input,EV_REP,REP_DELAY))!=0){
			gpio_keys_release(d);
			return r;
		}
		if((r=input_set_capability(&d->input,EV_REP,REP_PERIOD))!=0){
			gpio_keys_release(d);
			return r;
		}
		input_enable_softrepeat(&d->input,GPIO_KEYS_REPEAT_DELAY_MS,GPIO_KEYS_REPEAT_PERIOD_MS);
	}
	if(unlikely((r=input_register_device(&d->input))!=0)){
		gpio_keys_release(d);
		return r;
	}
	d->input_registered=true;
	if(!policy_initialized){
		r=input_power_policy_init();
		if(r&&r!=EEXIST){
			(void)input_unregister_device(&d->input);
			d->input_registered=false;
			gpio_keys_release(d);
			return r;
		}
		policy_initialized=true;
	}
	worker=task_create_kernel("gpio-keys",gpio_keys_worker,d);
	if(unlikely(!worker)){
		r=errno?:ENOMEM;
		(void)input_unregister_device(&d->input);
		d->input_registered=false;
		gpio_keys_release(d);
		return r;
	}
	d->worker=worker;
	if(unlikely((r=task_start(worker))!=0)){
		d->worker=NULL;
		task_free(worker);
		(void)input_unregister_device(&d->input);
		d->input_registered=false;
		gpio_keys_release(d);
		return r;
	}
	dev_info(dev,"registered %u GPIO key%s%s",d->count,d->count==1?"":"s",d->autorepeat?", autorepeat":"");
	return 0;
}

static int gpio_keys_remove(device*dev){
	struct gpio_keys_data*d=dev?dev->data:NULL;
	int r;
	if(!d)return 0;
	if((r=gpio_keys_stop(d))!=0)return r;
	if(d->input_registered){
		if((r=input_unregister_device(&d->input))!=0)return r;
		d->input_registered=false;
	}
	gpio_keys_release(d);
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
	.remove=gpio_keys_remove,
	.of=gpio_keys_of_match,
};

REGISTER_DRIVER(gpio_keys_driver);

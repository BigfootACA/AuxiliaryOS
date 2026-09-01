/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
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
#include<kernel/time/timer.h>
#include<kernel/connections/gpio.h>
#include<kernel/interaction/input/input.h>
#include<platform.h>
#include"gpio-keys.h"

#define GPIO_KEYS_POLL_MS 10U
#define GPIO_KEYS_DEBOUNCE_MS 20U
#define GPIO_KEYS_REPEAT_DELAY_MS 250U
#define GPIO_KEYS_REPEAT_PERIOD_MS 33U

struct gpio_key{
	device consumer;
	gpio_desc*gpio;
	const char*label;
	gpio_key_debounce_state debounce_state;
	unsigned code;
	unsigned debounce;
};

struct gpio_keys_data{
	input_dev input;
	struct gpio_key*keys;
	unsigned count;
	unsigned capacity;
	task*worker;
	bool autorepeat;
	bool stopping;
	bool input_registered;
};

unsigned gpio_key_debounce_update(
	gpio_key_debounce_state*state,bool sample,uint64_t now,
	unsigned debounce,bool*changed
){
	uint64_t elapsed;
	if(unlikely(!state||!changed))return UINT_MAX;
	*changed=false;
	if(sample!=state->sample){
		state->sample=sample;
		state->changed_at=now;
	}
	if(state->state==state->sample)return UINT_MAX;
	elapsed=now-state->changed_at;
	if(elapsed<debounce)return debounce-(unsigned)elapsed;
	state->state=state->sample;
	*changed=true;
	return UINT_MAX;
}

static void gpio_keys_scan(struct gpio_keys_data*d){
	uint64_t now=timer_read_milliseconds();
	bool changed,sync=false;
	int value;
	for(unsigned i=0;i<d->count;i++){
		struct gpio_key*key=&d->keys[i];
		value=gpiod_get_value(key->gpio);
		if(value<0||value>1)continue;
		(void)gpio_key_debounce_update(
			&key->debounce_state,!!value,now,key->debounce,&changed
		);
		if(changed){
			input_report_key(&d->input,key->code,key->debounce_state.state);
			sync=true;
		}
	}
	if(sync)input_sync(&d->input);
}

static int gpio_keys_worker(void*arg){
	struct gpio_keys_data*d=arg;
	while(!__atomic_load_n(&d->stopping,__ATOMIC_ACQUIRE)){
		task_msleep(GPIO_KEYS_POLL_MS);
		if(__atomic_load_n(&d->stopping,__ATOMIC_ACQUIRE))break;
		gpio_keys_scan(d);
	}
	return 0;
}

static int gpio_keys_add(device*dev,struct gpio_keys_data*d,fdt tree,int node){
	struct gpio_key*key;
	uint32_t code,debounce=GPIO_KEYS_DEBOUNCE_MS;
	int r,value;
	if(unlikely(d->count>=d->capacity))return EOVERFLOW;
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
	key->debounce_state.state=key->debounce_state.sample=!!value;
	if(unlikely((r=input_set_capability(&d->input,EV_KEY,key->code))!=0))goto fail;
	d->count++;
	return 0;
fail:
	gpiod_put(key->gpio);
	key->gpio=NULL;
	return r;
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

static void gpio_keys_release(struct gpio_keys_data*d){
	while(d->count){
		d->count--;
		gpiod_put(d->keys[d->count].gpio);
		d->keys[d->count].gpio=NULL;
	}
	free(d->keys);
	d->keys=NULL;
	d->capacity=0;
}

static int gpio_keys_cleanup(struct gpio_keys_data*d){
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

int gpio_keys_count_enabled(fdt tree,int parent,unsigned*out){
	unsigned count=0;
	int child;
	if(unlikely(!tree||parent<0||!out))return EINVAL;
	for(child=fdt_first_subnode(tree,parent);child>=0;child=fdt_next_subnode(tree,child)){
		of_node node={.fdt=tree,.node=child};
		if(!of_is_enabled(&node))continue;
		if(unlikely(count==UINT_MAX))return EOVERFLOW;
		count++;
	}
	if(!count)return ENODEV;
	*out=count;
	return 0;
}

static int gpio_keys_probe(device*dev){
	static bool policy_initialized;
	struct gpio_keys_data*d;
	task*worker;
	fdt tree;
	unsigned count;
	int child,r;
	if(unlikely(!dev||!dev->driver||!(d=dev->data)))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(&dev->of))))return ENODEV;
	if((r=gpio_keys_count_enabled(tree,dev->of.node,&count))!=0)return r;
	memzero(d,sizeof(*d));
	d->capacity=count;
	if(unlikely(count>SIZE_MAX/sizeof(*d->keys)))return EOVERFLOW;
	if(unlikely(!(d->keys=zalloc(count*sizeof(*d->keys)))))return ENOMEM;
	d->input=(input_dev){
		.name="gpio-keys",
		.dev=dev,
		.driver_data=d,
		.id={
			.bustype=BUS_HOST,
		},
		.kind=INPUT_DEVICE_BUTTONS,
	};
	for(child=fdt_first_subnode(tree,dev->of.node);child>=0;child=fdt_next_subnode(tree,child)){
		of_node node={.fdt=dev->of.fdt,.node=child};
		if(!of_is_enabled(&node))continue;
		if(unlikely((r=gpio_keys_add(dev,d,tree,child))!=0))goto fail;
	}
	d->autorepeat=fdt_getprop(tree,dev->of.node,"autorepeat",NULL)!=NULL;
	if(d->autorepeat){
		if((r=input_set_capability(&d->input,EV_REP,REP_DELAY))!=0)goto fail;
		if((r=input_set_capability(&d->input,EV_REP,REP_PERIOD))!=0)goto fail;
		input_enable_softrepeat(&d->input,GPIO_KEYS_REPEAT_DELAY_MS,GPIO_KEYS_REPEAT_PERIOD_MS);
	}
	if(unlikely((r=input_register_device(&d->input))!=0))goto fail;
	d->input_registered=true;
	if(!policy_initialized){
		r=input_power_policy_init();
		if(r&&r!=EEXIST)goto fail;
		policy_initialized=true;
	}
	worker=task_create_kernel("gpio-keys",gpio_keys_worker,d);
	if(unlikely(!worker)){
		r=errno?:ENOMEM;
		goto fail;
	}
	d->worker=worker;
	if(unlikely((r=task_start(worker))!=0)){
		d->worker=NULL;
		task_free(worker);
		goto fail;
	}
	dev_info(dev,"registered %u GPIO key%s%s",d->count,d->count==1?"":"s",d->autorepeat?", autorepeat":"");
	return 0;
fail:
	if(gpio_keys_cleanup(d)!=0)dev->remove_pending=true;
	return r;
}

static int gpio_keys_remove(device*dev){
	return gpio_keys_cleanup(dev?dev->data:NULL);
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

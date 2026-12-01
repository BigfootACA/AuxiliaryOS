/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* GPIO LED provider, based on Linux leds-gpio.c and the common LED binding. */

#define TAG "gpio-leds"
#include<defines.h>
#include<assert.h>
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
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/interaction/led.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/reboot.h>
#include"gpio-leds-private.h"

#define GPIO_LED_TIMER_DEFAULT_MS 500U
#define LED_COLOR_ID_MAX 15U

static const char*const gpio_led_colors[LED_COLOR_ID_MAX]={
	"white","red","green","blue","amber","violet","yellow","ir",
	"multi","rgb","purple","orange","pink","cyan","lime",
};

static bool gpio_led_has_property(of_node*node,const char*name){
	fdt tree=of_node_get_fdt(node);
	return tree&&fdt_getprop(tree,node->node,name,NULL)!=NULL;
}

static int gpio_led_set(led_device*led,unsigned brightness){
	gpio_led*gpio=led?led->private:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!gpio||!gpio->gpio))return EINVAL;
	flags=spinlock_lock_irqsave(&gpio->io_lock);
	r=gpiod_set_value(gpio->gpio,!gpio->force_off&&brightness!=0);
	spinlock_unlock_irqrestore(&gpio->io_lock,flags);
	return r;
}

static int gpio_led_get(led_device*led,unsigned*brightness){
	gpio_led*gpio=led?led->private:NULL;
	int value;
	if(unlikely(!gpio||!gpio->gpio||!brightness))return EINVAL;
	value=gpiod_get_value(gpio->gpio);
	if(value<0)return value;
	*brightness=value?led->max_brightness:0;
	return 0;
}

const led_ops gpio_led_ops={
	.set_brightness=gpio_led_set,
	.get_brightness=gpio_led_get,
};

static int gpio_led_make_name(gpio_led*gpio,of_node*node){
	char buffer[192];
	char*label=NULL,*function=NULL,*node_name=NULL;
	const char*color_name=NULL;
	uint32_t color,enumerator;
	int written,r=0;
	if(unlikely(!gpio||!node))return EINVAL;
	label=of_read_string(node,"label",NULL);
	if(label){
		gpio->name=label;
		return 0;
	}
	function=of_read_string(node,"function",NULL);
	if(of_read_u32(node,"color",&color)==0&&color<ARRAY_SIZE(gpio_led_colors))
		color_name=gpio_led_colors[color];
	if(function){
		if(of_read_u32(node,"function-enumerator",&enumerator)==0)
			written=snprintf(buffer,sizeof(buffer),"%s%s%s-%u",color_name?:"",color_name?":":"",function,enumerator);
		else written=snprintf(buffer,sizeof(buffer),"%s%s%s",color_name?:"",color_name?":":"",function);
	}else{
		node_name=of_get_name(node,NULL);
		if(!node_name){
			r=ENOMEM;
			goto done;
		}
		written=snprintf(buffer,sizeof(buffer),"%s%s%s",color_name?:"",color_name?":":"",node_name);
	}
	if(written<=0||written>=(int)sizeof(buffer))r=ENAMETOOLONG;
	else if(!(gpio->name=strdup(buffer)))r=ENOMEM;
done:
	free(function),free(node_name);
	return r;
}

static int gpio_led_parse_initial(gpio_led*gpio,of_node*node,unsigned*brightness,unsigned*maximum_out){
	char*state;
	uint32_t maximum=1,default_brightness;
	int value,r=0;
	if(unlikely(!gpio||!node||!brightness||!maximum_out))return EINVAL;
	if(of_read_u32(node,"max-brightness",&maximum)!=0)maximum=1;
	if(!maximum)return EINVAL;
	*maximum_out=maximum;
	state=of_read_string(node,"default-state",NULL);
	if(!state||!strcmp(state,"off"))*brightness=0;
	else if(!strcmp(state,"on")){
		if(of_read_u32(node,"default-brightness",&default_brightness)!=0)
			default_brightness=maximum;
		*brightness=MIN(default_brightness,maximum);
	}else if(!strcmp(state,"keep")){
		value=gpiod_get_value(gpio->gpio);
		if(value<0)r=value;
		else *brightness=value?maximum:0;
	}else r=EINVAL;
	free(state);
	return r;
}

static int gpio_led_parse_trigger(gpio_led*gpio,of_node*node){
	char*name;
	uint32_t value;
	int count,r;
	if(unlikely(!gpio||!node))return EINVAL;
	gpio->led.delay_on_ms=GPIO_LED_TIMER_DEFAULT_MS;
	gpio->led.delay_off_ms=GPIO_LED_TIMER_DEFAULT_MS;
	count=of_count_u32(node,"led-pattern");
	if(count==2&&of_read_u32_index(node,"led-pattern",0,&value)==0){
		gpio->led.delay_on_ms=value?:1U;
		if(of_read_u32_index(node,"led-pattern",1,&value)==0)
			gpio->led.delay_off_ms=value?:1U;
	}
	name=of_read_string(node,"linux,default-trigger",NULL);
	if(!name)return 0;
	r=led_trigger_from_name(name,&gpio->default_trigger);
	if(r==ENOTSUP){
		dev_warn(gpio->consumer.parent,"LED %s trigger %s is unavailable",gpio->name,name);
		r=0;
	}
	free(name);
	return r;
}

static int gpio_led_add(gpio_leds*data,fdt tree,int child,gpio_led*gpio){
	of_node node={
		.fdt=data->dev->of.fdt,
		.node=child,
	};
	unsigned brightness,maximum;
	int r;
	memzero(gpio,sizeof(*gpio));
	spinlock_init(&gpio->io_lock);
	gpio->consumer.of=node;
	gpio->consumer.parent=data->dev;
	(void)snprintf(gpio->consumer.id,sizeof(gpio->consumer.id),"gpio-led-%d",child);
	if((r=pinctrl_apply_default(&gpio->consumer))!=0)return r;
	if((r=gpio_led_make_name(gpio,&node))!=0)return r;
	if(unlikely(!(gpio->gpio=gpiod_get(&gpio->consumer,NULL,0)))){
		r=errno?:EINVAL;
		goto fail;
	}
	if((r=gpiod_request(gpio->gpio,gpio->name))!=0)goto fail;
	if((r=gpio_led_parse_initial(gpio,&node,&brightness,&maximum))!=0)goto fail;
	if((r=gpiod_direction_output(gpio->gpio,brightness!=0))!=0)goto fail;
	gpio->retain_state_suspended=gpio_led_has_property(&node,"retain-state-suspended");
	gpio->retain_state_shutdown=gpio_led_has_property(&node,"retain-state-shutdown");
	gpio->panic_indicator=gpio_led_has_property(&node,"panic-indicator");
	gpio->led=(led_device){
		.name=gpio->name,
		.dev=data->dev,
		.ops=&gpio_led_ops,
		.private=gpio,
		.brightness=brightness,
		.max_brightness=maximum,
		.trigger=LED_TRIGGER_NONE,
	};
	if((r=led_device_register(&gpio->led))!=0)goto fail;
	gpio->registered=true;
	if((r=gpio_led_parse_trigger(gpio,&node))!=0)goto fail;
	(void)tree;
	return 0;
fail:
	if(gpio->registered){
		int off=led_device_unregister(&gpio->led);
		// still registered: the core keeps using this LED; the caller counts it
		if(off&&off!=ENOENT)return r;
		gpio->registered=false;
	}
	if(gpio->gpio)gpiod_put(gpio->gpio);
	gpio->gpio=NULL;
	free(gpio->name),gpio->name=NULL;
	return r;
}

// A failed unregister leaves the LED registered and everything it uses held.
static int gpio_led_release(gpio_led*gpio,bool shutdown){
	int r;
	if(!gpio)return 0;
	if(gpio->registered){
		r=led_device_unregister(&gpio->led);
		if(r&&r!=ENOENT)return r;
		gpio->registered=false;
	}
	if(gpio->gpio){
		if(!shutdown||!gpio->retain_state_shutdown)
			(void)gpiod_set_value(gpio->gpio,false);
		gpiod_put(gpio->gpio),gpio->gpio=NULL;
	}
	free(gpio->name),gpio->name=NULL;
	return 0;
}

static void gpio_leds_reboot(kern_reboot_notify_data*notify){
	gpio_leds*data=notify?notify->data:NULL;
	if(!data)return;
	__atomic_store_n(&data->shutting_down,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<data->count;i++){
		gpio_led*gpio=&data->leds[i];
		uintn_t flags;
		if(!gpio->gpio||gpio->retain_state_shutdown)continue;
		__atomic_store_n(&gpio->led.worker_stop,true,__ATOMIC_RELEASE);
		flags=spinlock_lock_irqsave(&gpio->io_lock);
		gpio->force_off=true;
		(void)gpiod_set_value(gpio->gpio,false);
		spinlock_unlock_irqrestore(&gpio->io_lock,flags);
	}
}

/*
 * Stops at the first LED that will not unregister, keeping it and the ones
 * before it counted, so a later remove continues from there.
 */
int gpio_leds_cleanup(gpio_leds*data,bool shutdown){
	int r;
	if(!data)return 0;
	if(data->notifier_registered)
		(void)kern_reboot_notify_unregister(REBOOT_PRIO_EARLY,gpio_leds_reboot,data);
	data->notifier_registered=false;
	while(data->count){
		if((r=gpio_led_release(&data->leds[data->count-1],shutdown))!=0){
			// the LEDs left still need their reboot force-off
			data->notifier_registered=kern_reboot_notify_register(
				REBOOT_PRIO_EARLY,gpio_leds_reboot,data)==0;
			return r;
		}
		data->count--;
	}
	free(data->leds),data->leds=NULL;
	return 0;
}

static int gpio_leds_probe(device*dev){
	gpio_leds*data;
	of_node child_node;
	fdt tree;
	unsigned available=0;
	int child,r;
	if(unlikely(!dev||!(data=dev->data)))return EINVAL;
	tree=of_node_get_fdt(&dev->of);
	if(unlikely(!tree))return EINVAL;
	data->dev=dev;
	if((r=pinctrl_apply_default(dev))!=0)return r;
	fdt_for_each_subnode(child,tree,dev->of.node){
		child_node=(of_node){
			.fdt=dev->of.fdt,
			.node=child,
		};
		if(of_is_enabled(&child_node))available++;
	}
	if(!available)return ENODEV;
		if((size_t)available>SIZE_MAX/sizeof(*data->leds))return EOVERFLOW;
	data->leds=zalloc(available*sizeof(*data->leds));
	if(unlikely(!data->leds))return ENOMEM;
	fdt_for_each_subnode(child,tree,dev->of.node){
		child_node=(of_node){
			.fdt=dev->of.fdt,
			.node=child,
		};
		if(!of_is_enabled(&child_node))continue;
		if((r=gpio_led_add(data,tree,child,&data->leds[data->count]))!=0){
			if(data->leds[data->count].registered)data->count++;
			goto fail;
		}
		data->count++;
	}
	if((r=kern_reboot_notify_register(
		REBOOT_PRIO_EARLY,
		gpio_leds_reboot,
		data
	))!=0)goto fail;
	data->notifier_registered=true;
	/* No probe failure path follows worker creation: boot probes run before
	 * sched_start(), so a queued trigger cannot be joined during rollback. */
	for(unsigned i=0;i<data->count;i++){
		gpio_led*gpio=&data->leds[i];
		if(gpio->default_trigger==LED_TRIGGER_NONE)continue;
		r=led_set_trigger(&gpio->led,gpio->default_trigger);
		if(r)dev_warn(dev,"failed to start LED %s trigger: %s",gpio->name,strerror(r));
	}
	dev_info(dev,"registered %u GPIO LED%s",data->count,data->count==1?"":"s");
	return 0;
fail:
	{
		int cleanup=gpio_leds_cleanup(data,false);
		if(cleanup){
			dev->remove_pending=true;
			dev_err(dev,"LED unwind pending: the next remove continues it");
		}
		return r;
	}
}

static int gpio_leds_remove(device*dev){
	gpio_leds*data;
	if(unlikely(!dev||!(data=dev->data)))return EINVAL;
	return gpio_leds_cleanup(data,__atomic_load_n(&data->shutting_down,__ATOMIC_ACQUIRE));
}

static const of_match gpio_leds_matches[]={
	{"gpio-leds",NULL},
	{NULL,NULL},
};

static driver gpio_leds_driver={
	.id="gpio-leds",
	.name="GPIO LEDs",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(gpio_leds),
	.probe=gpio_leds_probe,
	.remove=gpio_leds_remove,
	.of=(of_match*)gpio_leds_matches,
};
REGISTER_DRIVER(gpio_leds_driver);

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * SFP cage attachment, registration and resource lifecycle management.
 */

#define TAG "sfp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/atomic.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/i2c.h>
#include<kernel/net/sfp.h>
#include<platform.h>
#include"sfp-internal.h"

void sfp_bus_detach(sfp_bus*bus){
	bool self_callback;
	uintn_t flags;
	if(!bus)return;
	flags=spinlock_lock_irqsave(&bus->lock);
	self_callback=bus->callback_task==task_current();
	if(self_callback){
		bus->started=false;
		bus->link=false;
		bus->ops=NULL;
		bus->upstream=NULL;
		wait_queue_wake_all(&bus->wait);
	}
	spinlock_unlock_irqrestore(&bus->lock,flags);
	if(self_callback){
		sfp_set_tx_disable(bus,true);
		return;
	}
	sfp_bus_stop(bus);
	flags=spinlock_lock_irqsave(&bus->lock);
	bus->ops=NULL;
	bus->upstream=NULL;
	spinlock_unlock_irqrestore(&bus->lock,flags);
	sfp_wait_callbacks(bus);
}

int sfp_bus_start(sfp_bus*bus){
	uintn_t flags;
	if(!bus)return EINVAL;
	flags=spinlock_lock_irqsave(&bus->lock);
	if(bus->stopping){
		spinlock_unlock_irqrestore(&bus->lock,flags);
		return ENODEV;
	}
	bus->started=true;
	wait_queue_wake_all(&bus->wait);
	spinlock_unlock_irqrestore(&bus->lock,flags);
	return 0;
}

void sfp_bus_stop(sfp_bus*bus){
	const sfp_upstream_ops*ops=NULL;
	void*upstream=NULL;
	bool link_changed,self_callback;
	uintn_t flags;
	if(!bus)return;
	flags=spinlock_lock_irqsave(&bus->lock);
	bus->started=false;
	link_changed=bus->link;
	self_callback=bus->callback_task==task_current();
	bus->link=false;
	wait_queue_wake_all(&bus->wait);
	spinlock_unlock_irqrestore(&bus->lock,flags);
	sfp_set_tx_disable(bus,true);
	if(link_changed&&!self_callback&&sfp_link_callback_begin(bus,false,&ops,&upstream)){
		if(ops->link_change)ops->link_change(upstream,false);
		sfp_callback_end(bus);
	}
}

bool sfp_bus_link(sfp_bus*bus){
	bool link=false;
	uintn_t flags;
	if(!bus)return false;
	flags=spinlock_lock_irqsave(&bus->lock);
	link=bus->link;
	spinlock_unlock_irqrestore(&bus->lock,flags);
	return link;
}

static void sfp_release_resources(sfp_bus*bus){
	if(!bus)return;
	for(unsigned i=0;i<ARRAY_SIZE(bus->rate_select);i++)
		if(bus->rate_select[i]){
			gpiod_free(bus->rate_select[i]);
			gpiod_put(bus->rate_select[i]);
			bus->rate_select[i]=NULL;
		}
	if(bus->tx_disable){
		gpiod_free(bus->tx_disable);
		gpiod_put(bus->tx_disable);
		bus->tx_disable=NULL;
	}
	if(bus->tx_fault){
		gpiod_free(bus->tx_fault);
		gpiod_put(bus->tx_fault);
		bus->tx_fault=NULL;
	}
	if(bus->los){
		gpiod_free(bus->los);
		gpiod_put(bus->los);
		bus->los=NULL;
	}
	if(bus->moddef){
		gpiod_free(bus->moddef);
		gpiod_put(bus->moddef);
		bus->moddef=NULL;
	}
	if(bus->i2c){
		i2c_put_adapter(bus->i2c);
		bus->i2c=NULL;
	}
}

int sfp_bus_unregister(sfp_bus*bus){
	sfp_bus**at;
	task*worker;
	bool resume=false;
	int r=0;
	uintn_t global_flags,flags;
	if(!bus)return EINVAL;
	if((r=mutex_lock_uninterruptible(&bus->lifecycle_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&bus->lock);
	if(bus->worker==task_current()||bus->callback_task==task_current()){
		spinlock_unlock_irqrestore(&bus->lock,flags);
		r=EDEADLK;
		goto out;
	}
	spinlock_unlock_irqrestore(&bus->lock,flags);
	/* Publish the stop while holding the registry lock so find/get cannot
	 * acquire a new reference after the bus has begun teardown. */
	global_flags=spinlock_lock_irqsave(&sfp_lock);
	for(at=&sfp_buses;*at&&*at!=bus;at=&(*at)->next);
	if(!*at){
		spinlock_unlock_irqrestore(&sfp_lock,global_flags);
		flags=spinlock_lock_irqsave(&bus->lock);
		if(bus->removed){
			spinlock_unlock_irqrestore(&bus->lock,flags);
			goto out;
		}
		resume=bus->stopping&&!bus->registered;
		spinlock_unlock_irqrestore(&bus->lock,flags);
		if(!resume){
			r=ENOENT;
			goto out;
		}
	}else{
		__atomic_store_n(&bus->stopping,true,__ATOMIC_RELEASE);
		*at=bus->next;
		bus->next=NULL;
		bus->registered=false;
		spinlock_unlock_irqrestore(&sfp_lock,global_flags);
	}

	flags=spinlock_lock_irqsave(&bus->lock);
	bus->started=false;
	bus->link=false;
	bus->ops=NULL;
	bus->upstream=NULL;
	worker=bus->worker;
	wait_queue_wake_all(&bus->wait);
	spinlock_unlock_irqrestore(&bus->lock,flags);
	sfp_set_tx_disable(bus,true);
	if(worker&&(r=task_join(worker,NULL))!=0)goto out;
	flags=spinlock_lock_irqsave(&bus->lock);
	bus->worker=NULL;
	spinlock_unlock_irqrestore(&bus->lock,flags);
	sfp_wait_callbacks(bus);
	/* Consumers own their references. Keep the unpublished teardown
	 * resumable instead of waiting forever for an attached MAC. */
	if(atomic_read(&bus->refs)>1){
		r=EBUSY;
		goto out;
	}
	sfp_release_resources(bus);
	flags=spinlock_lock_irqsave(&bus->lock);
	bus->removed=true;
	spinlock_unlock_irqrestore(&bus->lock,flags);
	out:
	mutex_unlock(&bus->lifecycle_lock);
	return r;
}

static int sfp_remove(device*dev){
	if(dev&&dev->data)
		return sfp_bus_unregister(dev->data);
	return EINVAL;
}

static int sfp_probe(device*dev){
	sfp_bus*bus;
	int r;
	if(!dev||!dev->data)return EINVAL;
	bus=dev->data;
	spinlock_init(&bus->lock);
	bus->dev=dev;
	mutex_init(&bus->callback_lock,"sfp-callback");
	mutex_init(&bus->lifecycle_lock,"sfp-lifecycle");
	bus->wait=(wait_queue)wait_queue_initiator("sfp-state");
	atomic_set(&bus->refs,1);
	bus->callbacks=bus->eeprom_retry=0;
	bus->callback_task=NULL;
	bus->present=bus->module_valid=bus->started=bus->link=false;
	bus->registered=bus->stopping=bus->removed=false;
	if(!(bus->i2c=sfp_find_i2c(&dev->of)))return EPROBE_DEFER;
	if((r=sfp_gpio_input(dev,"mod-def0",&bus->moddef)))goto fail;
	if((r=sfp_gpio_input(dev,"los",&bus->los)))goto fail;
	if((r=sfp_gpio_input(dev,"tx-fault",&bus->tx_fault)))goto fail;
	if((r=sfp_gpio_output(dev,"tx-disable",true,&bus->tx_disable)))goto fail;
	if((r=sfp_gpio_output(
		dev,"rate-select0",false,&bus->rate_select[0]
	)))goto fail;
	if((r=sfp_gpio_output(
		dev,"rate-select1",false,&bus->rate_select[1]
	)))goto fail;
	if(!(bus->worker=task_create_kernel_ex(
		"sfp-state",sfp_monitor,bus,TASK_PRIORITY_DEFAULT,false
	))){
		r=ENOMEM;
		goto fail;
	}
	if((r=task_start(bus->worker))!=0){
		task_free(bus->worker);
		bus->worker=NULL;
		goto fail;
	}
	uintn_t flags=spinlock_lock_irqsave(&sfp_lock);
	bus->next=sfp_buses;
	sfp_buses=bus;
	bus->registered=true;
	spinlock_unlock_irqrestore(&sfp_lock,flags);
	dev_info(dev,"SFP cage registered on I2C adapter %d",bus->i2c->nr);
	return 0;
	fail:
	sfp_release_resources(bus);
	return r;
}

static of_match sfp_of_match[]={
	{.compatible="sff,sfp"},
	{.compatible="sff,sff"},
	{NULL,NULL},
};

static driver sfp_driver={
	.id="sfp",
	.name="SFF SFP cage",
	.type=DRIVER_NET_PHY,
	.data_size=sizeof(sfp_bus),
	.of=sfp_of_match,
	.probe=sfp_probe,
	.remove=sfp_remove,
};
REGISTER_DRIVER(sfp_driver);

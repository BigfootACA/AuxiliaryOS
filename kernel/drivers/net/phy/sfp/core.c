/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * SFF-8472 SFP cage support adapted from Linux sfp.c.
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
#include<string.h>
#include<list.h>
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

#define SFP_EEPROM_A0 0x50
#define SFP_EEPROM_A2 0x51
#define SFP_ID_SIZE   96
#define SFP_PHYS_ID   0x03

spinlock sfp_lock=spinlock_initiator;
sfp_bus*sfp_buses;

static int sfp_callback_lock(sfp_bus*bus){
	int r;
	do{
		r=mutex_lock(&bus->callback_lock);
	}while(r==EINTR);
	return r;
}

static void sfp_callback_drop(sfp_bus*bus){
	uintn_t flags;
	flags=spinlock_lock_irqsave(&bus->lock);
	if(WARN_ON(!bus->callbacks)){
		spinlock_unlock_irqrestore(&bus->lock,flags);
		return;
	}
	bus->callbacks--;
	wait_queue_wake_all(&bus->wait);
	spinlock_unlock_irqrestore(&bus->lock,flags);
}

static bool sfp_callback_begin(
	sfp_bus*bus,const sfp_upstream_ops**ops,void**upstream
){
	uintn_t flags;
	bool active=false;
	if(!bus||!ops||!upstream)return false;
	flags=spinlock_lock_irqsave(&bus->lock);
	if(!bus->stopping&&bus->ops){
		*ops=bus->ops;
		*upstream=bus->upstream;
		bus->callbacks++;
		active=true;
	}
	spinlock_unlock_irqrestore(&bus->lock,flags);
	if(!active)return false;
	if(sfp_callback_lock(bus)!=0){
		sfp_callback_drop(bus);
		return false;
	}
	flags=spinlock_lock_irqsave(&bus->lock);
	active=!bus->stopping&&bus->ops==*ops&&bus->upstream==*upstream;
	if(active)bus->callback_task=task_current();
	spinlock_unlock_irqrestore(&bus->lock,flags);
	if(!active){
		mutex_unlock(&bus->callback_lock);
		sfp_callback_drop(bus);
	}
	return active;
}

bool sfp_link_callback_begin(
	sfp_bus*bus,bool link,const sfp_upstream_ops**ops,void**upstream
){
	uintn_t flags;
	bool active=false;
	if(!bus||!ops||!upstream)return false;
	flags=spinlock_lock_irqsave(&bus->lock);
	if(!bus->stopping&&bus->ops&&bus->link==link){
		*ops=bus->ops;
		*upstream=bus->upstream;
		bus->callbacks++;
		active=true;
	}
	spinlock_unlock_irqrestore(&bus->lock,flags);
	if(!active)return false;
	if(sfp_callback_lock(bus)!=0){
		sfp_callback_drop(bus);
		return false;
	}
	flags=spinlock_lock_irqsave(&bus->lock);
	active=!bus->stopping&&bus->ops==*ops&&bus->upstream==*upstream&&
		bus->link==link;
	if(active)bus->callback_task=task_current();
	spinlock_unlock_irqrestore(&bus->lock,flags);
	if(!active){
		mutex_unlock(&bus->callback_lock);
		sfp_callback_drop(bus);
	}
	return active;
}

void sfp_callback_end(sfp_bus*bus){
	uintn_t flags;
	if(!bus)return;
	flags=spinlock_lock_irqsave(&bus->lock);
	bus->callback_task=NULL;
	spinlock_unlock_irqrestore(&bus->lock,flags);
	mutex_unlock(&bus->callback_lock);
	sfp_callback_drop(bus);
}

void sfp_wait_callbacks(sfp_bus*bus){
	uintn_t flags;
	if(!bus)return;
	flags=spinlock_lock_irqsave(&bus->lock);
	while(bus->callbacks){
		int r=wait_queue_wait_guarded_irqsave(
			&bus->wait,&bus->lock,&flags
		);
		if(r){
			spinlock_unlock_irqrestore(&bus->lock,flags);
			task_msleep(1);
			flags=spinlock_lock_irqsave(&bus->lock);
		}
	}
	spinlock_unlock_irqrestore(&bus->lock,flags);
}

int sfp_gpio_input(device*dev,const char*name,gpio_desc**out){
	gpio_desc*gpio;
	errno=0;
	if(!(gpio=gpiod_get_optional(dev,name,0))){
		if(errno==0||errno==ENOENT||errno==ENODEV){
			*out=NULL;
			return 0;
		}
		return errno;
	}
	if(gpiod_request(gpio,name)!=0){
		gpiod_put(gpio);
		return errno?:EIO;
	}
	if(gpiod_direction_input(gpio)!=0){
		gpiod_free(gpio);
		gpiod_put(gpio);
		return errno?:EIO;
	}
	*out=gpio;
	return 0;
}

int sfp_gpio_output(
	device*dev,const char*name,bool value,gpio_desc**out
){
	gpio_desc*gpio;
	errno=0;
	if(!(gpio=gpiod_get_optional(dev,name,0))){
		if(errno==0||errno==ENOENT||errno==ENODEV){
			*out=NULL;
			return 0;
		}
		return errno;
	}
	if(gpiod_request(gpio,name)!=0){
		gpiod_put(gpio);
		return errno?:EIO;
	}
	if(gpiod_direction_output(gpio,value)!=0){
		gpiod_free(gpio);
		gpiod_put(gpio);
		return errno?:EIO;
	}
	*out=gpio;
	return 0;
}

i2c_adapter*sfp_find_i2c(of_node*node){
	of_phandle_args args;
	i2c_adapter*adapter;
	if(of_parse_phandle_with_fixed_args(
		node,"i2c-bus",0,0,&args
	)!=0)return NULL;
	for(int nr=0;nr<1024;nr++)if((adapter=i2c_get_adapter(nr))){
		if(adapter->of_node&&adapter->of_node->fdt==args.node.fdt&&adapter->of_node->node==args.node.node)return adapter;
		i2c_put_adapter(adapter);
	}
	return NULL;
}

int sfp_bus_read_eeprom(
	sfp_bus*bus,uint8_t address,uint8_t offset,void*buffer,size_t length
){
	uint8_t*data=buffer;
	if(!bus||!buffer||(address!=SFP_EEPROM_A0&&address!=SFP_EEPROM_A2)||length>(size_t)(UINT8_MAX+1U-offset))return EINVAL;
	if(!bus->i2c||__atomic_load_n(&bus->stopping,__ATOMIC_ACQUIRE))return ENODEV;
	if(!length)return 0;
	if(i2c_get_functionality(bus->i2c)&I2C_FUNC_I2C){
		i2c_msg messages[2]={
			{
				.addr=address,
				.len=1,
				.buf=&offset,
			},
			{
				.addr=address,
				.flags=I2C_M_RD,
				.len=(uint16_t)length,
				.buf=data,
			},
		};
		int done=0,r=i2c_transfer(bus->i2c,messages,2,&done);
		return r?r:(done==2?0:EIO);
	}
	if(!(i2c_get_functionality(bus->i2c)&I2C_FUNC_SMBUS_READ_BYTE_DATA))
		return ENOTSUP;
	for(size_t i=0;i<length;i++){
		i2c_client client={
			.addr=address,
			.adapter=bus->i2c,
		};
		int r=i2c_smbus_read_byte_data(
			&client,(uint8_t)(offset+i),&data[i]
		);
		if(r)return r;
	}
	return 0;
}

static uint8_t sfp_checksum(const uint8_t*data,size_t length){
	uint8_t sum=0;
	for(size_t i=0;i<length;i++)sum=(uint8_t)(sum+data[i]);
	return sum;
}

static void sfp_copy_string(char*out,size_t out_size,const uint8_t*in,size_t n){
	while(n&&in[n-1]==' ')n--;
	if(n>=out_size)n=out_size-1;
	memcpy(out,in,n);
	out[n]=0;
}

static int sfp_read_module(sfp_bus*bus,sfp_module_info*info){
	uint8_t id[SFP_ID_SIZE];
	int r=sfp_bus_read_eeprom(bus,SFP_EEPROM_A0,0,id,sizeof(id));
	if(r)return r;
	if(id[0]!=SFP_PHYS_ID||sfp_checksum(id,64)||sfp_checksum(id+64,32))
		return EPROTO;
	memzero(info,sizeof(*info));
	info->identifier=id[0];
	info->connector=id[2];
	memcpy(info->compliance,id+3,sizeof(info->compliance));
	info->encoding=id[11];
	info->nominal_bitrate_kbps=(uint32_t)id[12]*100000U;
	sfp_copy_string(info->vendor,sizeof(info->vendor),id+20,16);
	sfp_copy_string(info->part,sizeof(info->part),id+40,16);
	sfp_copy_string(info->revision,sizeof(info->revision),id+56,4);
	sfp_copy_string(info->serial,sizeof(info->serial),id+68,16);
	sfp_copy_string(info->date,sizeof(info->date),id+84,8);
	info->diagnostics=!!(id[92]&BIT(6));
	return 0;
}

static bool sfp_gpio_value(gpio_desc*gpio,bool default_value){
	int value;
	if(!gpio)return default_value;
	value=gpiod_get_value(gpio);
	return value==0?false:(value==1?true:default_value);
}

void sfp_set_tx_disable(sfp_bus*bus,bool disable){
	if(bus->tx_disable)(void)gpiod_set_value(bus->tx_disable,disable);
}

int sfp_monitor(void*arg){
	sfp_bus*bus=arg;
	for(;;){
		const sfp_upstream_ops*ops=NULL;
		void*upstream=NULL;
		bool present=sfp_gpio_value(bus->moddef,true);
		bool inserted=false,removed=false,notify_remove=false;
		bool link_changed=false;
		bool enable_tx,link,tx_fault,los;
		uintn_t flags=spinlock_lock_irqsave(&bus->lock);
		if(bus->stopping){
			spinlock_unlock_irqrestore(&bus->lock,flags);
			break;
		}
		if(present&&!bus->present)bus->eeprom_retry=0;
		if(present&&!bus->module_valid&&!bus->eeprom_retry){
			inserted=true;
			bus->eeprom_retry=10;
		}
		if(bus->eeprom_retry)bus->eeprom_retry--;
		if(!present&&bus->present)removed=true;
		bus->present=present;
		spinlock_unlock_irqrestore(&bus->lock,flags);
		if(inserted){
			sfp_module_info info;
			int module_error;
			task_msleep(50);
			module_error=sfp_read_module(bus,&info);
			/* MOD_DEF0 may change during the debounce or EEPROM transfer. */
			if(!sfp_gpio_value(bus->moddef,true))continue;
			if(module_error==0){
				flags=spinlock_lock_irqsave(&bus->lock);
				if(!bus->stopping){
					bus->module=info;
					bus->module_valid=true;
				}
				spinlock_unlock_irqrestore(&bus->lock,flags);
				if(sfp_callback_begin(bus,&ops,&upstream)){
					if(ops->module_insert)ops->module_insert(upstream,&info);
					sfp_callback_end(bus);
				}
			}else if(!__atomic_load_n(&bus->stopping,__ATOMIC_ACQUIRE))
				log_warn("%s: unable to read valid SFP EEPROM",bus->dev->id);
		}
		if(removed){
			sfp_set_tx_disable(bus,true);
			flags=spinlock_lock_irqsave(&bus->lock);
			notify_remove=bus->module_valid;
			bus->module_valid=false;
			bus->eeprom_retry=0;
			spinlock_unlock_irqrestore(&bus->lock,flags);
			if(notify_remove&&sfp_callback_begin(bus,&ops,&upstream)){
				if(ops->module_remove)ops->module_remove(upstream);
				sfp_callback_end(bus);
			}
		}
		/* GPIO providers may sleep; never call them under the state lock. */
		tx_fault=sfp_gpio_value(bus->tx_fault,false);
		los=sfp_gpio_value(bus->los,false);
		flags=spinlock_lock_irqsave(&bus->lock);
		enable_tx=bus->started&&bus->present&&bus->module_valid&&
			!tx_fault&&!bus->stopping;
		link=enable_tx&&!los;
		if(link!=bus->link){
			bus->link=link;
			link_changed=true;
		}
		spinlock_unlock_irqrestore(&bus->lock,flags);
		sfp_set_tx_disable(bus,!enable_tx);
		if(link_changed&&sfp_link_callback_begin(
			bus,link,&ops,&upstream
		)){
			if(ops->link_change)ops->link_change(upstream,link);
			sfp_callback_end(bus);
		}
		flags=spinlock_lock_irqsave(&bus->lock);
		if(!bus->stopping)(void)wait_queue_wait_guarded_irqsave_timeout(
			&bus->wait,&bus->lock,&flags,100
		);
		spinlock_unlock_irqrestore(&bus->lock,flags);
	}
	return 0;
}

sfp_bus*sfp_bus_find(const of_node*node){
	sfp_bus*bus;
	uintn_t flags;
	if(!node)return NULL;
	flags=spinlock_lock_irqsave(&sfp_lock);
	for(bus=sfp_buses;bus;bus=bus->next){
		if(!bus->registered||__atomic_load_n(&bus->stopping,__ATOMIC_ACQUIRE))continue;
		if(bus->dev->of.fdt!=node->fdt||bus->dev->of.node!=node->node)continue;
		atomic_inc(&bus->refs);
		break;
	}
	spinlock_unlock_irqrestore(&sfp_lock,flags);
	return bus;
}

sfp_bus*sfp_bus_get(sfp_bus*bus){
	if(!bus||__atomic_load_n(&bus->stopping,__ATOMIC_ACQUIRE))return NULL;
	atomic_inc(&bus->refs);
	if(__atomic_load_n(&bus->stopping,__ATOMIC_ACQUIRE)){
		sfp_bus_put(bus);
		return NULL;
	}
	return bus;
}

void sfp_bus_put(sfp_bus*bus){
	uintn_t previous;
	if(!bus)return;
	/* atomic_dec() returns the value before subtraction in this libc.  Two is
	 * therefore the normal last-consumer transition to the provider's one. */
	previous=atomic_dec(&bus->refs);
	if(WARN_ON(previous<=1)){
		atomic_inc(&bus->refs);
		return;
	}
	if(previous==2)wait_queue_wake_all(&bus->wait);
}

sfp_bus*sfp_bus_get_by_phandle(of_node*consumer,const char*property){
	of_phandle_args args;
	if(!consumer||!property||of_parse_phandle_with_fixed_args(
		consumer,property,0,0,&args
	)!=0)return NULL;
	return sfp_bus_find(&args.node);
}

int sfp_bus_attach(sfp_bus*bus,void*private,const sfp_upstream_ops*ops){
	const sfp_upstream_ops*callback_ops=NULL;
	void*callback_upstream=NULL;
	sfp_module_info module;
	bool valid,link;
	uintn_t flags;
	if(!bus||!ops)return EINVAL;
	flags=spinlock_lock_irqsave(&bus->lock);
	if(bus->stopping){
		spinlock_unlock_irqrestore(&bus->lock,flags);
		return ENODEV;
	}
	if(bus->ops){
		spinlock_unlock_irqrestore(&bus->lock,flags);
		return EBUSY;
	}
	bus->ops=ops;
	bus->upstream=private;
	module=bus->module;
	valid=bus->module_valid;
	link=bus->link;
	spinlock_unlock_irqrestore(&bus->lock,flags);
	if(sfp_callback_begin(bus,&callback_ops,&callback_upstream)){
		if(valid&&callback_ops->module_insert)
			callback_ops->module_insert(callback_upstream,&module);
		if(callback_ops->link_change)
			callback_ops->link_change(callback_upstream,link);
		sfp_callback_end(bus);
	}
	return 0;
}

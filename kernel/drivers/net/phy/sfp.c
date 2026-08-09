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
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/gpio.h>
#include<kernel/i2c.h>
#include<kernel/net/sfp.h>
#include<platform.h>

#define SFP_EEPROM_A0 0x50
#define SFP_EEPROM_A2 0x51
#define SFP_ID_SIZE   96
#define SFP_PHYS_ID   0x03

struct sfp_bus{
	spinlock lock;
	device*dev;
	i2c_adapter*i2c;
	gpio_desc*moddef;
	gpio_desc*los;
	gpio_desc*tx_fault;
	gpio_desc*tx_disable;
	gpio_desc*rate_select[2];
	task*worker;
	const sfp_upstream_ops*ops;
	void*upstream;
	sfp_module_info module;
	sfp_bus*next;
	unsigned eeprom_retry;
	bool present;
	bool module_valid;
	bool started;
	bool link;
};

static spinlock sfp_lock=spinlock_initiator;
static sfp_bus*sfp_buses;

static int sfp_gpio_input(device*dev,const char*name,gpio_desc**out){
	gpio_desc*gpio;
	errno=0;
	if(!(gpio=gpiod_get_optional(dev,name,0))){
		if(errno==0||errno==ENOENT||errno==ENODEV){*out=NULL;return 0;}
		return errno;
	}
	if(gpiod_request(gpio,name)!=0){gpiod_put(gpio);return errno?:EIO;}
	if(gpiod_direction_input(gpio)!=0){
		gpiod_free(gpio),gpiod_put(gpio);
		return errno?:EIO;
	}
	*out=gpio;
	return 0;
}

static int sfp_gpio_output(
	device*dev,const char*name,bool value,gpio_desc**out
){
	gpio_desc*gpio;
	errno=0;
	if(!(gpio=gpiod_get_optional(dev,name,0))){
		if(errno==0||errno==ENOENT||errno==ENODEV){*out=NULL;return 0;}
		return errno;
	}
	if(gpiod_request(gpio,name)!=0){gpiod_put(gpio);return errno?:EIO;}
	if(gpiod_direction_output(gpio,value)!=0){
		gpiod_free(gpio),gpiod_put(gpio);
		return errno?:EIO;
	}
	*out=gpio;
	return 0;
}

static i2c_adapter*sfp_find_i2c(of_node*node){
	of_phandle_args args;
	i2c_adapter*adapter;
	if(of_parse_phandle_with_fixed_args(
		node,"i2c-bus",0,0,&args
	)!=0)return NULL;
	for(int nr=0;nr<1024;nr++)if((adapter=i2c_get_adapter(nr))){
		if(adapter->of_node&&
		   adapter->of_node->fdt==args.node.fdt&&
		   adapter->of_node->node==args.node.node)return adapter;
		i2c_put_adapter(adapter);
	}
	return NULL;
}

int sfp_bus_read_eeprom(
	sfp_bus*bus,uint8_t address,uint8_t offset,void*buffer,size_t length
){
	uint8_t*data=buffer;
	if(!bus||!buffer||(address!=SFP_EEPROM_A0&&address!=SFP_EEPROM_A2)||
	   length>(size_t)(UINT8_MAX+1U-offset))return EINVAL;
	if(!length)return 0;
	if(i2c_get_functionality(bus->i2c)&I2C_FUNC_I2C){
		i2c_msg messages[2]={
			{.addr=address,.len=1,.buf=&offset},
			{.addr=address,.flags=I2C_M_RD,.len=(uint16_t)length,.buf=data},
		};
		int done=0,r=i2c_transfer(bus->i2c,messages,2,&done);
		return r?r:(done==2?0:EIO);
	}
	if(!(i2c_get_functionality(bus->i2c)&I2C_FUNC_SMBUS_READ_BYTE_DATA))
		return ENOTSUP;
	for(size_t i=0;i<length;i++){
		i2c_client client={.addr=address,.adapter=bus->i2c};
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
	memcpy(out,in,n),out[n]=0;
}

static int sfp_read_module(sfp_bus*bus,sfp_module_info*info){
	uint8_t id[SFP_ID_SIZE];
	int r=sfp_bus_read_eeprom(bus,SFP_EEPROM_A0,0,id,sizeof(id));
	if(r)return r;
	if(id[0]!=SFP_PHYS_ID||sfp_checksum(id,64)||sfp_checksum(id+64,32))
		return EPROTO;
	memzero(info,sizeof(*info));
	info->identifier=id[0],info->connector=id[2];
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

static void sfp_set_tx_disable(sfp_bus*bus,bool disable){
	if(bus->tx_disable)(void)gpiod_set_value(bus->tx_disable,disable);
}

static int sfp_monitor(void*arg){
	sfp_bus*bus=arg;
	for(;;){
		const sfp_upstream_ops*ops;
		void*upstream;
		bool present=sfp_gpio_value(bus->moddef,true);
		bool inserted=false,removed=false,link_changed=false;
		bool enable_tx,link;
		spinlock_lock(&bus->lock);
		if(present&&!bus->present)bus->eeprom_retry=0;
		if(present&&!bus->module_valid&&!bus->eeprom_retry){
			inserted=true;
			bus->eeprom_retry=10;
		}
		if(bus->eeprom_retry)bus->eeprom_retry--;
		if(!present&&bus->present)removed=true;
		bus->present=present;
		ops=bus->ops,upstream=bus->upstream;
		spinlock_unlock(&bus->lock);
		if(inserted){
			sfp_module_info info;
			task_msleep(50);
			if(sfp_read_module(bus,&info)==0){
				spinlock_lock(&bus->lock);
				bus->module=info,bus->module_valid=true;
				ops=bus->ops,upstream=bus->upstream;
				spinlock_unlock(&bus->lock);
				if(ops&&ops->module_insert)
					ops->module_insert(upstream,&info);
			}else log_warn("%s: unable to read valid SFP EEPROM",bus->dev->id);
		}
		if(removed){
			sfp_set_tx_disable(bus,true);
			spinlock_lock(&bus->lock);
			bus->module_valid=false,bus->eeprom_retry=0;
			ops=bus->ops,upstream=bus->upstream;
			spinlock_unlock(&bus->lock);
			if(ops&&ops->module_remove)ops->module_remove(upstream);
		}
		spinlock_lock(&bus->lock);
		enable_tx=bus->started&&bus->present&&bus->module_valid&&
			!sfp_gpio_value(bus->tx_fault,false);
		link=enable_tx&&!sfp_gpio_value(bus->los,false);
		if(link!=bus->link)bus->link=link,link_changed=true;
		ops=bus->ops,upstream=bus->upstream;
		spinlock_unlock(&bus->lock);
		sfp_set_tx_disable(bus,!enable_tx);
		if(link_changed&&ops&&ops->link_change)
			ops->link_change(upstream,link);
		task_msleep(100);
	}
	return 0;
}

sfp_bus*sfp_bus_find(const of_node*node){
	sfp_bus*bus;
	if(!node)return NULL;
	spinlock_lock(&sfp_lock);
	for(bus=sfp_buses;bus;bus=bus->next)
		if(bus->dev->of.fdt==node->fdt&&bus->dev->of.node==node->node)break;
	spinlock_unlock(&sfp_lock);
	return bus;
}

sfp_bus*sfp_bus_get_by_phandle(of_node*consumer,const char*property){
	of_phandle_args args;
	if(!consumer||!property||of_parse_phandle_with_fixed_args(
		consumer,property,0,0,&args
	)!=0)return NULL;
	return sfp_bus_find(&args.node);
}

int sfp_bus_attach(sfp_bus*bus,void*private,const sfp_upstream_ops*ops){
	sfp_module_info module;
	bool valid,link;
	if(!bus||!ops)return EINVAL;
	spinlock_lock(&bus->lock);
	if(bus->ops){spinlock_unlock(&bus->lock);return EBUSY;}
	bus->ops=ops,bus->upstream=private;
	module=bus->module,valid=bus->module_valid,link=bus->link;
	spinlock_unlock(&bus->lock);
	if(valid&&ops->module_insert)ops->module_insert(private,&module);
	if(ops->link_change)ops->link_change(private,link);
	return 0;
}

void sfp_bus_detach(sfp_bus*bus){
	if(!bus)return;
	sfp_bus_stop(bus);
	spinlock_lock(&bus->lock);
	bus->ops=NULL,bus->upstream=NULL;
	spinlock_unlock(&bus->lock);
}

int sfp_bus_start(sfp_bus*bus){
	if(!bus)return EINVAL;
	spinlock_lock(&bus->lock),bus->started=true,spinlock_unlock(&bus->lock);
	return 0;
}

void sfp_bus_stop(sfp_bus*bus){
	if(!bus)return;
	spinlock_lock(&bus->lock),bus->started=false,spinlock_unlock(&bus->lock);
	sfp_set_tx_disable(bus,true);
}

bool sfp_bus_link(sfp_bus*bus){
	bool link=false;
	if(!bus)return false;
	spinlock_lock(&bus->lock),link=bus->link,spinlock_unlock(&bus->lock);
	return link;
}

static int sfp_probe(device*dev){
	sfp_bus*bus;
	int r;
	if(!dev||!dev->data)return EINVAL;
	bus=dev->data,spinlock_init(&bus->lock),bus->dev=dev;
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
	spinlock_lock(&sfp_lock),bus->next=sfp_buses,sfp_buses=bus,
	spinlock_unlock(&sfp_lock);
	if(!(bus->worker=task_create_kernel("sfp-state",sfp_monitor,bus))){
		r=ENOMEM;
		goto fail_list;
	}
	if((r=task_start(bus->worker))!=0){
		task_free(bus->worker),bus->worker=NULL;
		goto fail_list;
	}
	dev_info(dev,"SFP cage registered on I2C adapter %d",bus->i2c->nr);
	return 0;
	fail_list:
	spinlock_lock(&sfp_lock);
	if(sfp_buses==bus)sfp_buses=bus->next;
	else for(sfp_bus*it=sfp_buses;it;it=it->next)if(it->next==bus){
		it->next=bus->next;
		break;
	}
	bus->next=NULL;
	spinlock_unlock(&sfp_lock);
	fail:
	for(unsigned i=0;i<ARRAYLEN(bus->rate_select);i++)
		if(bus->rate_select[i]){
			gpiod_free(bus->rate_select[i]);
			gpiod_put(bus->rate_select[i]);
			bus->rate_select[i]=NULL;
		}
	if(bus->tx_disable){
		gpiod_free(bus->tx_disable),gpiod_put(bus->tx_disable);
		bus->tx_disable=NULL;
	}
	if(bus->tx_fault){
		gpiod_free(bus->tx_fault),gpiod_put(bus->tx_fault);
		bus->tx_fault=NULL;
	}
	if(bus->los){gpiod_free(bus->los),gpiod_put(bus->los);bus->los=NULL;}
	if(bus->moddef){
		gpiod_free(bus->moddef),gpiod_put(bus->moddef);
		bus->moddef=NULL;
	}
	if(bus->i2c){i2c_put_adapter(bus->i2c);bus->i2c=NULL;}
	return r;
}

static of_match sfp_of_match[]={
	{.compatible="sff,sfp"},
	{.compatible="sff,sff"},
	{NULL,NULL},
};

static driver sfp_driver={
	.id="sfp",.name="SFF SFP cage",
	.type=DRIVER_SFP,.data_size=sizeof(sfp_bus),
	.of=sfp_of_match,.probe=sfp_probe,
};
REGISTER_DRIVER(sfp_driver);

/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * AT24-compatible serial EEPROM driver
 */

#define TAG "at24"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/log.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/i2c.h>
#include<kernel/timer.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/at24.h>
#include<kernel/eeprom.h>
#include<platform.h>

#define AT24_WRITE_TIMEOUT_MS 25
#define AT24_POLL_SPINS 1024
#define AT24_MAX_PAGE_SIZE 256

typedef struct at24_chip{
	uint32_t size;
	uint16_t page_size;
	uint8_t address_width;
}at24_chip;

typedef struct at24_data{
	i2c_client*client;
	const at24_chip*chip;
	mutex lock;
	eeprom_device eeprom;
	char eeprom_name[64];
	bool readonly;
}at24_data;

#define AT24_CHIP(_name,_size,_page,_width) \
	static const at24_chip _name={(_size),(_page),(_width)}
AT24_CHIP(chip_24c01,128,8,1);
AT24_CHIP(chip_24c02,256,8,1);
AT24_CHIP(chip_24c04,512,16,1);
AT24_CHIP(chip_24c08,1024,16,1);
AT24_CHIP(chip_24c16,2048,16,1);
AT24_CHIP(chip_24c32,4096,32,2);
AT24_CHIP(chip_24c64,8192,32,2);
AT24_CHIP(chip_24c128,16384,64,2);
AT24_CHIP(chip_24c256,32768,64,2);
AT24_CHIP(chip_24c512,65536,128,2);
AT24_CHIP(chip_24c1024,131072,256,2);
#undef AT24_CHIP

#define AT24_ID(_name,_chip) {.name=_name,.driver_data=(uintptr_t)&_chip}
static const i2c_device_id at24_ids[]={
	AT24_ID("at24c01",chip_24c01),AT24_ID("at24c02",chip_24c02),
	AT24_ID("at24c04",chip_24c04),AT24_ID("at24c08",chip_24c08),
	AT24_ID("at24c16",chip_24c16),AT24_ID("at24c32",chip_24c32),
	AT24_ID("at24c64",chip_24c64),AT24_ID("at24c128",chip_24c128),
	AT24_ID("at24c256",chip_24c256),AT24_ID("at24c512",chip_24c512),
	AT24_ID("at24c1024",chip_24c1024),{}
};
#undef AT24_ID

#define AT24_OF(_name,_chip) {.compatible=_name,.data=&_chip}
static const of_match at24_of_matches[]={
	AT24_OF("atmel,24c01",chip_24c01),AT24_OF("atmel,24c02",chip_24c02),
	AT24_OF("atmel,24c04",chip_24c04),AT24_OF("atmel,24c08",chip_24c08),
	AT24_OF("atmel,24c16",chip_24c16),AT24_OF("atmel,24c32",chip_24c32),
	AT24_OF("atmel,24c64",chip_24c64),AT24_OF("atmel,24c128",chip_24c128),
	AT24_OF("atmel,24c256",chip_24c256),AT24_OF("atmel,24c512",chip_24c512),
	AT24_OF("atmel,24c1024",chip_24c1024),{}
};
#undef AT24_OF

static i2c_driver at24_driver;

static int at24_read_raw(i2c_client*client,uint32_t offset,void*buf,size_t len);
static int at24_write_raw(i2c_client*client,uint32_t offset,const void*buf,size_t len);

static int at24_eeprom_read(eeprom_device*eeprom,uint32_t offset,
	void*buf,size_t len){
	at24_data*data=eeprom?eeprom->priv:NULL;
	return data?at24_read_raw(data->client,offset,buf,len):ENODEV;
}

static int at24_eeprom_write(eeprom_device*eeprom,uint32_t offset,
	const void*buf,size_t len){
	at24_data*data=eeprom?eeprom->priv:NULL;
	return data?at24_write_raw(data->client,offset,buf,len):ENODEV;
}

static const eeprom_ops at24_eeprom_ops={
	.read=at24_eeprom_read,
	.write=at24_eeprom_write,
};

static at24_data*at24_get(i2c_client*client){
	if(unlikely(!client||client->driver!=&at24_driver||!client->data))return NULL;
	return client->data;
}

static eeprom_device*at24_eeprom_get(i2c_client*client){
	at24_data*data=at24_get(client);
	return data?&data->eeprom:NULL;
}

static uint32_t at24_bank_size(const at24_data*data){
	return UINT32_C(1)<<(data->chip->address_width*8);
}

static void at24_address(const at24_data*data,uint32_t offset,uint16_t*addr,
	uint8_t*bytes){
	uint32_t bank_size=at24_bank_size(data);
	*addr=(uint16_t)(data->client->addr+offset/bank_size);
	if(data->chip->address_width==2)bytes[0]=(uint8_t)(offset>>8);
	bytes[data->chip->address_width-1]=(uint8_t)offset;
}

static int at24_ack_poll(at24_data*data,uint16_t addr){
	i2c_msg msg={.addr=addr};
	uint64_t deadline=0;
	unsigned spins=AT24_POLL_SPINS;
	int r,done;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+AT24_WRITE_TIMEOUT_MS;
	for(;;){
		r=i2c_transfer(data->client->adapter,&msg,1,&done);
		if(!r&&done==1)return 0;
		if(!r)r=EIO;
		if(r!=ENXIO&&r!=EAGAIN&&r!=EBUSY)return r?:EIO;
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		}else if(!--spins)RET(ETIMEDOUT);
		cpu_relax();
	}
}

size_t at24_size(i2c_client*client){
	at24_data*data=at24_get(client);
	return data?data->chip->size:0;
}

size_t at24_page_size(i2c_client*client){
	at24_data*data=at24_get(client);
	return data?data->chip->page_size:0;
}

bool at24_is_readonly(i2c_client*client){
	at24_data*data=at24_get(client);
	return !data||data->readonly;
}

static int at24_read_raw(i2c_client*client,uint32_t offset,void*buf,size_t len){
	at24_data*data=at24_get(client);
	uint8_t address[2]={0};
	uint8_t*out=buf;
	uint32_t bank_size;
	size_t chunk;
	uint16_t addr;
	int r=0,done;
	if(unlikely(!data||(!buf&&len)))RET(EINVAL);
	if(unlikely(offset>data->chip->size||len>data->chip->size-offset))RET(EINVAL);
	if(!len)return 0;
	bank_size=at24_bank_size(data);
	CHKRET(mutex_lock(&data->lock));
	while(len){
		at24_address(data,offset,&addr,address);
		chunk=MIN(len,(size_t)(bank_size-offset%bank_size));
		chunk=MIN(chunk,(size_t)UINT16_MAX);
		i2c_msg msgs[]={
			{.addr=addr,.len=data->chip->address_width,.buf=address},
			{.addr=addr,.flags=I2C_M_RD,.len=(uint16_t)chunk,.buf=out},
		};
		r=i2c_transfer(client->adapter,msgs,2,&done);
		if(r||done!=2){r=r?:EIO;break;}
		offset+=(uint32_t)chunk,out+=chunk,len-=chunk;
	}
	mutex_unlock(&data->lock);
	return r;
}

static int at24_write_raw(i2c_client*client,uint32_t offset,const void*buf,size_t len){
	at24_data*data=at24_get(client);
	const uint8_t*in=buf;
	uint8_t packet[AT24_MAX_PAGE_SIZE+2];
	uint32_t bank_size;
	size_t chunk;
	uint16_t addr;
	int r=0,done;
	if(unlikely(!data||(!buf&&len)))RET(EINVAL);
	if(unlikely(data->readonly))RET(EROFS);
	if(unlikely(offset>data->chip->size||len>data->chip->size-offset))RET(EINVAL);
	if(!len)return 0;
	bank_size=at24_bank_size(data);
	CHKRET(mutex_lock(&data->lock));
	while(len){
		at24_address(data,offset,&addr,packet);
		chunk=MIN(len,(size_t)(data->chip->page_size-offset%data->chip->page_size));
		chunk=MIN(chunk,(size_t)(bank_size-offset%bank_size));
		memcpy(packet+data->chip->address_width,in,chunk);
		i2c_msg msg={.addr=addr,.len=(uint16_t)(data->chip->address_width+chunk),
			.buf=packet};
		r=i2c_transfer(client->adapter,&msg,1,&done);
		if(r||done!=1){r=r?:EIO;break;}
		if((r=at24_ack_poll(data,addr))!=0)break;
		offset+=(uint32_t)chunk,in+=chunk,len-=chunk;
	}
	mutex_unlock(&data->lock);
	return r;
}

int at24_read(i2c_client*client,uint32_t offset,void*buf,size_t len){
	eeprom_device*eeprom=at24_eeprom_get(client);
	return eeprom?eeprom_read(eeprom,offset,buf,len):ENODEV;
}

int at24_write(i2c_client*client,uint32_t offset,const void*buf,size_t len){
	eeprom_device*eeprom=at24_eeprom_get(client);
	return eeprom?eeprom_write(eeprom,offset,buf,len):ENODEV;
}

static int at24_probe(i2c_client*client,const i2c_device_id*id){
	const at24_chip*chip=NULL;
	at24_data*data;
	fdt tree;
	uint32_t banks;
	int r;
	if(unlikely(!client||client->data))RET(EINVAL);
	if(client->of_match)chip=client->of_match->data;
	else if(id)chip=(const at24_chip*)id->driver_data;
	if(unlikely(!chip||!chip->size||!chip->page_size||
		chip->page_size>AT24_MAX_PAGE_SIZE||
		(chip->address_width!=1&&chip->address_width!=2)))RET(EINVAL);
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))RET(ENOTSUP);
	banks=(chip->size+((UINT32_C(1)<<(chip->address_width*8))-1))>>
		(chip->address_width*8);
	if(unlikely(!banks||client->addr>0x7f||banks-1>0x7f-client->addr))RET(EINVAL);
	if(unlikely(!(data=zalloc(sizeof(*data)))))RET(ENOMEM);
	data->client=client,data->chip=chip;
	mutex_init(&data->lock,"at24");
	tree=of_node_get_fdt(&client->of_node);
	data->readonly=tree&&fdt_getprop(tree,client->of_node.node,"read-only",NULL);
	snprintf(data->eeprom_name,sizeof(data->eeprom_name),"%s@%02x",
		client->name,client->addr);
	data->eeprom=(eeprom_device){
		.name=data->eeprom_name,
		.ops=&at24_eeprom_ops,
		.priv=data,
		.size=chip->size,
		.write_size=chip->page_size,
		.read_only=data->readonly,
	};
	if(unlikely((r=eeprom_register_device(&data->eeprom))!=0)){
		free(data);
		return r;
	}
	client->data=data;
	log_info("%s at 0x%02x: %u bytes, %u-byte pages%s",client->name,
		client->addr,chip->size,chip->page_size,data->readonly?", read-only":"");
	return 0;
}

static void at24_remove(i2c_client*client){
	at24_data*data;
	if(!client||(data=client->data)==NULL)return;
	client->data=NULL;
	eeprom_unregister_device(&data->eeprom);
	free(data);
}

static i2c_driver at24_driver={
	.name="at24",
	.id_table=at24_ids,
	.of_match_table=at24_of_matches,
	.probe=at24_probe,
	.remove=at24_remove,
};

int at24_register_driver(void){
	if(at24_driver.registered)return 0;
	return i2c_register_driver(&at24_driver);
}

int at24_unregister_driver(void){
	if(!at24_driver.registered)return 0;
	return i2c_unregister_driver(&at24_driver);
}

static void at24_init(void){
	int r=at24_register_driver();
	if(r&&r!=EEXIST)log_warn("failed to register AT24 driver: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(at24_init);

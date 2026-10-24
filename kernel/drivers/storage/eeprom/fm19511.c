/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Fudan Microelectronics FM19511 dual-interface NFC Forum Type 2 tag. The
 * host side is a 16-bit addressed I2C memory: the tag area from 0, the
 * configuration registers at the top. The tag is published read-only, sized
 * by its capability container; its contents belong to the phone that wrote them.
 */

#define TAG "fm19511"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/storage/eeprom.h>

#define FM19511_REG_WAKE        0xffffU
#define FM19511_REG_STANDBY     0xffe1U
#define FM19511_STANDBY_OFF     0x01U
#define FM19511_WRITE_MS        6U
#define FM19511_HEADER          16U
#define FM19511_CC_MAGIC        0xe1U
#define FM19511_CHUNK           64U

typedef struct fm19511_device{
	i2c_client*client;
	eeprom_device eeprom;
	char name[32];
}fm19511_device;

static int fm19511_read_raw(fm19511_device*tag,uint16_t address,void*buffer,uint16_t length){
	uint8_t command[2]={(uint8_t)(address>>8),(uint8_t)address};
	i2c_msg messages[2]={
		{.addr=tag->client->addr,.flags=0,.len=sizeof(command),.buf=command},
		{.addr=tag->client->addr,.flags=I2C_M_RD,.len=length,.buf=buffer},
	};
	int done=0;
	return i2c_transfer(tag->client->adapter,messages,2,&done);
}

static int fm19511_write_register(fm19511_device*tag,uint16_t address,uint8_t value){
	uint8_t command[3]={(uint8_t)(address>>8),(uint8_t)address,value};
	i2c_msg message={.addr=tag->client->addr,.flags=0,.len=sizeof(command),.buf=command};
	int done=0,r;
	if((r=i2c_transfer(tag->client->adapter,&message,1,&done))==0)msleep(FM19511_WRITE_MS);
	return r;
}

static int fm19511_read(eeprom_device*eeprom,uint32_t offset,void*buffer,size_t length){
	fm19511_device*tag=eeprom?eeprom->priv:NULL;
	uint8_t*out=buffer;
	int r;
	if(!tag||(!buffer&&length))return EINVAL;
	while(length){
		uint16_t chunk=(uint16_t)MIN(length,(size_t)FM19511_CHUNK);
		if((r=fm19511_read_raw(tag,(uint16_t)offset,out,chunk))!=0)return r;
		offset+=chunk,out+=chunk,length-=chunk;
	}
	return 0;
}

static const eeprom_ops fm19511_ops={
	.read=fm19511_read,
};

static int fm19511_probe(i2c_client*client,const i2c_device_id*id){
	fm19511_device*tag;
	uint8_t header[FM19511_HEADER],wake;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))return EINVAL;
	if(!(tag=zalloc(sizeof(*tag))))return ENOMEM;
	tag->client=client;
	/* As the vendor driver: the first access only wakes the chip, then auto standby is turned off. */
	(void)fm19511_read_raw(tag,FM19511_REG_WAKE,&wake,1);
	if((r=fm19511_write_register(tag,FM19511_REG_STANDBY,FM19511_STANDBY_OFF))!=0)goto fail;
	if((r=fm19511_read_raw(tag,0,header,sizeof(header)))!=0)goto fail;
	if(header[12]!=FM19511_CC_MAGIC){
		dev_info(client->adapter->dev,"FM19511 at %#x holds no NFC Forum tag (CC %02x)",client->addr,header[12]);
		r=ENODEV;
		goto fail;
	}
	snprintf(tag->name,sizeof(tag->name),"fm19511-%d-%02x",client->adapter->nr,client->addr);
	tag->eeprom=(eeprom_device){
		.name=tag->name,
		.dev=client->adapter->dev,
		.ops=&fm19511_ops,
		.priv=tag,
		.size=FM19511_HEADER+header[14]*8U,
		.read_only=true,
	};
	if((r=eeprom_register_device(&tag->eeprom))!=0)goto fail;
	client->data=tag;
	dev_info(
		client->adapter->dev,"%s: NFC Forum Type 2 tag v%u.%u, %u bytes, UID %02x%02x%02x%02x%02x%02x%02x",
		tag->name,header[13]>>4,header[13]&15U,tag->eeprom.size,
		header[0],header[1],header[2],header[4],header[5],header[6],header[7]
	);
	return 0;
fail:
	free(tag);
	return r;
}

static int fm19511_remove(i2c_client*client){
	fm19511_device*tag=client?client->data:NULL;
	int r;
	if(!tag)return 0;
	if((r=eeprom_unregister_device(&tag->eeprom))!=0)return r;
	client->data=NULL;
	free(tag);
	return 0;
}

static const i2c_device_id fm19511_ids[]={
	{"fm19511",0},
	{{0},0},
};
static const of_match fm19511_matches[]={
	{"fm,fm19511",NULL},
	{NULL,NULL},
};
static i2c_driver fm19511_driver={
	.name="fm19511",
	.id_table=fm19511_ids,
	.of_match_table=fm19511_matches,
	.probe=fm19511_probe,
	.remove=fm19511_remove,
};

static void fm19511_init(void){
	int r=i2c_register_driver(&fm19511_driver);
	if(r&&r!=EEXIST)log_warn("I2C registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(fm19511_init);

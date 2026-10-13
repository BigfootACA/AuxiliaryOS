/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Analog Devices ADM1266 cascaded power sequencer monitor. */

#define TAG "adm1266"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/connections/i2c.h>
#include<kernel/sensors/hwmon.h>
#include<kernel/sensors/pmbus.h>

#define ADM1266_PAGES 17U

typedef struct adm1266_channel{
	uint8_t page;
	uint8_t command;
}adm1266_channel;

typedef struct adm1266_data{
	i2c_client*client;
	device dev;
	pmbus_device pmbus;
	hwmon_device hwmon;
	adm1266_channel channels[ADM1266_PAGES];
	hwmon_channel_info channel_info[ADM1266_PAGES];
	char labels[ADM1266_PAGES][16];
	char name[64];
	int8_t vout_exponent;
}adm1266_data;

static int adm1266_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	adm1266_data*data=hwmon?hwmon->private:NULL;
	adm1266_channel*item;
	uint16_t raw;
	int64_t converted;
	int r;
	if(unlikely(!data||!value||channel>=ADM1266_PAGES))return EINVAL;
	item=&data->channels[channel];
	if((r=mutex_lock(&data->pmbus.lock))!=0)return r;
	if((r=pmbus_set_page(&data->pmbus,item->page))==0)
		r=pmbus_read_word(&data->pmbus,item->command,&raw);
	if(!r){
		r=pmbus_linear16_to_micro(raw,data->vout_exponent,&converted);
		if(!r)*value=converted/1000;
	}
	mutex_unlock(&data->pmbus.lock);
	return r;
}

static const hwmon_ops adm1266_hwmon_ops={
	.read=adm1266_read,
};

static int adm1266_probe(i2c_client*client,const i2c_device_id*id){
	adm1266_data*data;
	uint8_t mode;
	uint32_t functions;
	int exponent;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	functions=i2c_get_functionality(client->adapter);
	if(unlikely((functions&(I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA))!=
		(I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA)))return ENOTSUP;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	data->vout_exponent=-9;
	if((r=pmbus_init(&data->pmbus,client))!=0)goto fail;
	if((r=mutex_lock(&data->pmbus.lock))!=0)goto fail;
	r=pmbus_set_page(&data->pmbus,0);
	if(!r)r=pmbus_read_byte(&data->pmbus,PMBUS_VOUT_MODE,&mode);
	mutex_unlock(&data->pmbus.lock);
	if(r)goto fail;
	if((mode&0xe0U)!=0U){
		r=ENOTSUP;
		goto fail;
	}
	exponent=(int)(mode&0x1fU);
	if(exponent&0x10)exponent|=~0x1f;
	data->vout_exponent=(int8_t)exponent;
	for(unsigned page=0;page<ADM1266_PAGES;page++){
		adm1266_channel*item=&data->channels[page];
		item->page=(uint8_t)page;
		item->command=PMBUS_READ_VOUT;
		snprintf(data->labels[page],sizeof(data->labels[page]),"vout%u",page+1U);
		data->channel_info[page]=(hwmon_channel_info){
			.type=HWMON_SENSOR_VOLTAGE,
			.number=page+1U,
			.label=data->labels[page],
		};
	}
	snprintf(data->name,sizeof(data->name),"adm1266-%d-%02x",client->adapter->nr,client->addr);
	data->dev=(device){
		.id="adm1266",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	data->hwmon=(hwmon_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&adm1266_hwmon_ops,
		.channel_info=data->channel_info,
		.channel_count=ADM1266_PAGES,
		.private=data,
	};
	client->data=data;
	if((r=hwmon_device_register(&data->hwmon))!=0){
		client->data=NULL;
		goto fail;
	}
	dev_info(&data->dev,"ADM1266 power monitor at 0x%02x with %u channels",client->addr,ADM1266_PAGES);
	return 0;
fail:
	free(data);
	return r;
}

static int adm1266_remove(i2c_client*client){
	adm1266_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=hwmon_device_unregister(&data->hwmon))!=0)return r;
	client->data=NULL;
	free(data);
	return 0;
}

static const i2c_device_id adm1266_ids[]={
	{"adm1266",0},
	{{0},0},
};

static const of_match adm1266_of_matches[]={
	{"adi,adm1266",NULL},
	{NULL,NULL},
};

static i2c_driver adm1266_driver={
	.name="adm1266",
	.id_table=adm1266_ids,
	.of_match_table=adm1266_of_matches,
	.probe=adm1266_probe,
	.remove=adm1266_remove,
};

static void adm1266_init(void){
	int r=i2c_register_driver(&adm1266_driver);
	if(r&&r!=EEXIST)log_warn("ADM1266 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(adm1266_init);

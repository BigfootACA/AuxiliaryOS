/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Maxim MAX31785 multi-page fan controller. */

#define TAG "max31785"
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

#define MAX31785_NR_PAGES 23U
#define MAX31785_NR_FAN_PAGES 6U
#define MAX31785_MAX_CHANNELS (MAX31785_NR_PAGES+17U+MAX31785_NR_FAN_PAGES)
#define MAX31785_MFR_REVISION 0x9bU
#define MAX31785_REVISION 0x3030U
#define MAX31785A_REVISION 0x3040U
#define MAX31785B_REVISION 0x3061U

typedef enum max31785_channel_kind{
	MAX31785_VOLTAGE,
	MAX31785_TEMPERATURE,
	MAX31785_FAN,
}max31785_channel_kind;

typedef struct max31785_channel{
	max31785_channel_kind kind;
	uint8_t page;
	uint8_t command;
}max31785_channel;

typedef struct max31785_data{
	i2c_client*client;
	device dev;
	pmbus_device pmbus;
	hwmon_device hwmon;
	hwmon_channel_info channels[MAX31785_MAX_CHANNELS];
	max31785_channel channel_data[MAX31785_MAX_CHANNELS];
	char labels[MAX31785_MAX_CHANNELS][16];
	char name[64];
	size_t channel_count;
}max31785_data;

static int max31785_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	max31785_data*data=hwmon?hwmon->private:NULL;
	max31785_channel*item;
	uint16_t raw;
	int r;
	if(unlikely(!data||!value||channel>=data->channel_count))return EINVAL;
	item=&data->channel_data[channel];
	if((r=mutex_lock(&data->pmbus.lock))!=0)return r;
	if((r=pmbus_set_page(&data->pmbus,item->page))!=0)goto out;
	if((r=pmbus_read_word(&data->pmbus,item->command,&raw))!=0)goto out;
	switch(item->kind){
		case MAX31785_VOLTAGE:
			/* MAX31785 VOUT is direct, in millivolts. */
			*value=raw;
			break;
		case MAX31785_TEMPERATURE:
			/* Direct temperature has a 0.01 degree Celsius LSB. */
			*value=(int64_t)(int16_t)raw*10;
			break;
		case MAX31785_FAN:
			*value=raw;
			break;
		default:
			r=EINVAL;
			break;
	}
out:
	mutex_unlock(&data->pmbus.lock);
	return r;
}

static const hwmon_ops max31785_hwmon_ops={
	.read=max31785_read,
};

static void max31785_add_channel(
	max31785_data*data,max31785_channel_kind kind,uint8_t page,
	uint8_t command,const char*prefix
){
	size_t index=data->channel_count++;
	max31785_channel*item=&data->channel_data[index];
	item->kind=kind,item->page=page,item->command=command;
	snprintf(data->labels[index],sizeof(data->labels[index]),"%s%u",prefix,(unsigned)page+1U);
	data->channels[index]=(hwmon_channel_info){
		.type=kind==MAX31785_VOLTAGE?HWMON_SENSOR_VOLTAGE:
			kind==MAX31785_TEMPERATURE?HWMON_SENSOR_TEMPERATURE:HWMON_SENSOR_FAN,
		.number=(unsigned)index+1U,
		.label=data->labels[index],
	};
}

static int max31785_probe(i2c_client*client,const i2c_device_id*id){
	max31785_data*data;
	uint16_t revision;
	uint32_t functions;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	functions=i2c_get_functionality(client->adapter);
	if(unlikely((functions&(I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA))!=
		(I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA)))return ENOTSUP;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	if((r=pmbus_init(&data->pmbus,client))!=0)goto fail;
	if((r=mutex_lock(&data->pmbus.lock))!=0)goto fail;
	r=pmbus_set_page(&data->pmbus,0xff);
	if(!r)r=pmbus_read_word(&data->pmbus,MAX31785_MFR_REVISION,&revision);
	mutex_unlock(&data->pmbus.lock);
	if(r)goto fail;
	if(revision!=MAX31785_REVISION&&revision!=MAX31785A_REVISION&&revision!=MAX31785B_REVISION){
		r=ENODEV;
		goto fail;
	}
	for(unsigned page=0;page<MAX31785_NR_PAGES;page++)
		max31785_add_channel(data,MAX31785_VOLTAGE,(uint8_t)page,PMBUS_READ_VOUT,"in");
	for(unsigned page=6;page<MAX31785_NR_PAGES;page++)
		max31785_add_channel(data,MAX31785_TEMPERATURE,(uint8_t)page,PMBUS_READ_TEMPERATURE_1,"temp");
	for(unsigned page=0;page<MAX31785_NR_FAN_PAGES;page++)
		max31785_add_channel(data,MAX31785_FAN,(uint8_t)page,PMBUS_READ_FAN_SPEED_1,"fan");
	snprintf(data->name,sizeof(data->name),"max31785-%d-%02x",client->adapter->nr,client->addr);
	data->dev=(device){
		.id="max31785",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	data->hwmon=(hwmon_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&max31785_hwmon_ops,
		.channel_info=data->channels,
		.channel_count=data->channel_count,
		.private=data,
	};
	client->data=data;
	if((r=hwmon_device_register(&data->hwmon))!=0){
		client->data=NULL;
		goto fail;
	}
	dev_info(&data->dev,"MAX31785 fan controller at 0x%02x with %u channels",client->addr,(unsigned)data->channel_count);
	return 0;
fail:
	free(data);
	return r;
}

static int max31785_remove(i2c_client*client){
	max31785_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=hwmon_device_unregister(&data->hwmon))!=0)return r;
	client->data=NULL;
	free(data);
	return 0;
}

static const i2c_device_id max31785_ids[]={
	{"max31785",0},
	{"max31785a",0},
	{"max31785b",0},
	{{0},0},
};

static const of_match max31785_of_matches[]={
	{"maxim,max31785",NULL},
	{"maxim,max31785a",NULL},
	{"maxim,max31785b",NULL},
	{NULL,NULL},
};

static i2c_driver max31785_driver={
	.name="max31785",
	.id_table=max31785_ids,
	.of_match_table=max31785_of_matches,
	.probe=max31785_probe,
	.remove=max31785_remove,
};

static void max31785_init(void){
	int r=i2c_register_driver(&max31785_driver);
	if(r&&r!=EEXIST)log_warn("MAX31785 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(max31785_init);

/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Maxim MAX34451 multi-channel PMBus monitor. */

#define TAG "max34451"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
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

#define MAX34451_MAX_CHANNELS 37U
#define MAX34451_CONFIG 0xe4U
#define MAX34451_CONFIG_MASK 0x3fU
#define MAX34451_REVISION_NA6 0x0012U

typedef enum max34451_channel_kind{
	MAX34451_VOLTAGE_IN,
	MAX34451_VOLTAGE_OUT,
	MAX34451_CURRENT_IN,
	MAX34451_CURRENT_OUT,
	MAX34451_TEMPERATURE,
}max34451_channel_kind;

typedef struct max34451_channel{
	max34451_channel_kind kind;
	uint8_t page;
	uint8_t command;
	int8_t exponent;
}max34451_channel;

typedef struct max34451_data{
	i2c_client*client;
	device dev;
	pmbus_device pmbus;
	hwmon_device hwmon;
	max34451_channel channels[MAX34451_MAX_CHANNELS];
	hwmon_channel_info channel_info[MAX34451_MAX_CHANNELS];
	char labels[MAX34451_MAX_CHANNELS][16];
	char name[64];
	size_t channel_count;
	bool na6;
}max34451_data;

static int64_t max34451_convert(const max34451_channel*channel,uint16_t raw){
	int exponent=-channel->exponent+3;
	return pmbus_scale_decimal((int16_t)raw,exponent);
}

static int max34451_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	max34451_data*data=hwmon?hwmon->private:NULL;
	max34451_channel*item;
	uint16_t raw;
	int r;
	if(unlikely(!data||!value||channel>=data->channel_count))return EINVAL;
	item=&data->channels[channel];
	if((r=mutex_lock(&data->pmbus.lock))!=0)return r;
	if((r=pmbus_set_page(&data->pmbus,item->page))==0)
		r=pmbus_read_word(&data->pmbus,item->command,&raw);
	if(!r)*value=max34451_convert(item,raw);
	mutex_unlock(&data->pmbus.lock);
	return r;
}

static const hwmon_ops max34451_hwmon_ops={
	.read=max34451_read,
};

static void max34451_add_channel(
	max34451_data*data,max34451_channel_kind kind,uint8_t page,
	uint8_t command,int8_t exponent,const char*prefix
){
	size_t index=data->channel_count++;
	data->channels[index]=(max34451_channel){
		.kind=kind,.page=page,.command=command,.exponent=exponent,
	};
	snprintf(data->labels[index],sizeof(data->labels[index]),"%s%u",prefix,(unsigned)page+1U);
	data->channel_info[index]=(hwmon_channel_info){
		.type=kind==MAX34451_VOLTAGE_IN||kind==MAX34451_VOLTAGE_OUT?
			HWMON_SENSOR_VOLTAGE:
			kind==MAX34451_CURRENT_IN||kind==MAX34451_CURRENT_OUT?
			HWMON_SENSOR_CURRENT:HWMON_SENSOR_TEMPERATURE,
		.number=(unsigned)index+1U,
		.label=data->labels[index],
	};
}

static int max34451_probe(i2c_client*client,const i2c_device_id*id){
	max34451_data*data;
	uint16_t revision,config;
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
	r=pmbus_set_page(&data->pmbus,0);
	if(!r)r=pmbus_read_word(&data->pmbus,PMBUS_MFR_REVISION,&revision);
	mutex_unlock(&data->pmbus.lock);
	if(r)goto fail;
	data->na6=revision>=MAX34451_REVISION_NA6;
	for(unsigned page=0;page<16;page++){
		if((r=mutex_lock(&data->pmbus.lock))!=0)goto fail;
		r=pmbus_set_page(&data->pmbus,(uint8_t)page);
		if(!r)r=pmbus_read_word(&data->pmbus,MAX34451_CONFIG,&config);
		mutex_unlock(&data->pmbus.lock);
		if(r)goto fail;
		switch(config&MAX34451_CONFIG_MASK){
			case 0x10:
			case 0x20:
				max34451_add_channel(data,MAX34451_VOLTAGE_OUT,(uint8_t)page,PMBUS_READ_VOUT,3,"vout");
				if(data->na6)max34451_add_channel(data,MAX34451_VOLTAGE_IN,(uint8_t)page,PMBUS_READ_VIN,3,"vin");
				break;
			case 0x21:
				max34451_add_channel(data,MAX34451_VOLTAGE_OUT,(uint8_t)page,PMBUS_READ_VOUT,3,"vout");
				if(data->na6)max34451_add_channel(data,MAX34451_VOLTAGE_IN,(uint8_t)page,PMBUS_READ_VIN,3,"vin");
				break;
			case 0x22:
			case 0x23:
				max34451_add_channel(data,MAX34451_CURRENT_OUT,(uint8_t)page,PMBUS_READ_IOUT,2,"iout");
				if(data->na6)max34451_add_channel(data,MAX34451_CURRENT_IN,(uint8_t)page,PMBUS_READ_IIN,2,"iin");
				break;
			default:
				break;
		}
	}
	for(unsigned page=16;page<=20;page++)
		max34451_add_channel(data,MAX34451_TEMPERATURE,(uint8_t)page,PMBUS_READ_TEMPERATURE_1,2,"temp");
	snprintf(data->name,sizeof(data->name),"max34451-%d-%02x",client->adapter->nr,client->addr);
	data->dev=(device){
		.id="max34451",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	data->hwmon=(hwmon_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&max34451_hwmon_ops,
		.channel_info=data->channel_info,
		.channel_count=data->channel_count,
		.private=data,
	};
	client->data=data;
	if((r=hwmon_device_register(&data->hwmon))!=0){
		client->data=NULL;
		goto fail;
	}
	dev_info(&data->dev,"MAX34451 power monitor at 0x%02x with %u channels",client->addr,(unsigned)data->channel_count);
	return 0;
fail:
	free(data);
	return r;
}

static int max34451_remove(i2c_client*client){
	max34451_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=hwmon_device_unregister(&data->hwmon))!=0)return r;
	client->data=NULL;
	free(data);
	return 0;
}

static const i2c_device_id max34451_ids[]={
	{"max34451",0},
	{{0},0},
};

static const of_match max34451_of_matches[]={
	{"maxim,max34451",NULL},
	{NULL,NULL},
};

static i2c_driver max34451_driver={
	.name="max34451",
	.id_table=max34451_ids,
	.of_match_table=max34451_of_matches,
	.probe=max34451_probe,
	.remove=max34451_remove,
};

static void max34451_init(void){
	int r=i2c_register_driver(&max34451_driver);
	if(r&&r!=EEXIST)log_warn("MAX34451 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(max34451_init);

/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Texas Instruments TMP421 family temperature sensor. */

#define TAG "tmp421"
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

#define TMP421_MAX_CHANNELS 4U
#define TMP421_CONFIG_REG_1 0x09U
#define TMP421_CONFIG_RANGE 0x04U
#define TMP421_TEMP_MSB(_channel) ((uint8_t)(_channel))
#define TMP421_TEMP_LSB(_channel) ((uint8_t)(0x10U+(_channel)))

typedef struct tmp421_data{
	i2c_client*client;
	device dev;
	hwmon_device hwmon;
	hwmon_channel_info channels[TMP421_MAX_CHANNELS];
	uint16_t raw[TMP421_MAX_CHANNELS];
	unsigned channel_count;
	uint8_t config;
	char name[64];
}tmp421_data;

static const char*tmp421_labels[TMP421_MAX_CHANNELS]={
	"temp1","temp2","temp3","temp4",
};

static int tmp421_read_reg(tmp421_data*data,uint8_t reg,uint8_t*value){
	i2c_msg msgs[2];
	uint8_t command=reg;
	int done,r;
	if(unlikely(!data||!data->client||!data->client->adapter||!value))return EINVAL;
	msgs[0]=(i2c_msg){
		.addr=data->client->addr,
		.flags=data->client->flags&I2C_M_TEN,
		.len=1,
		.buf=&command,
	};
	msgs[1]=(i2c_msg){
		.addr=data->client->addr,
		.flags=(data->client->flags&I2C_M_TEN)|I2C_M_RD,
		.len=1,
		.buf=value,
	};
	r=i2c_transfer(data->client->adapter,msgs,ARRAY_SIZE(msgs),&done);
	if(r)return r;
	if(unlikely(done!=ARRAY_SIZE(msgs)))return EIO;
	return 0;
}

static int tmp421_refresh(tmp421_data*data){
	uint8_t msb,lsb;
	int r;
	if(unlikely(!data||!data->channel_count||data->channel_count>TMP421_MAX_CHANNELS))return EINVAL;
	if((r=tmp421_read_reg(data,TMP421_CONFIG_REG_1,&data->config))!=0)return r;
	for(unsigned channel=0;channel<data->channel_count;channel++){
		if((r=tmp421_read_reg(data,TMP421_TEMP_MSB(channel),&msb))!=0)return r;
		if((r=tmp421_read_reg(data,TMP421_TEMP_LSB(channel),&lsb))!=0)return r;
		data->raw[channel]=(uint16_t)(((uint16_t)msb<<8)|lsb);
	}
	return 0;
}

static int64_t tmp421_temp_from_raw(uint16_t raw,bool extended){
	int32_t value=(int32_t)(raw&~0x0fU);
	int64_t scaled;
	if(extended)value-=64*256;
	else value=(int16_t)value;
	scaled=(int64_t)value*1000;
	if(scaled>=0)return (scaled+128)/256;
	return -((-scaled+128)/256);
}

static int tmp421_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	tmp421_data*data=hwmon?hwmon->private:NULL;
	int r;
	if(unlikely(!data||!value||channel>=data->channel_count))return EINVAL;
	if((r=tmp421_refresh(data))!=0)return r;
	*value=tmp421_temp_from_raw(data->raw[channel],!!(data->config&TMP421_CONFIG_RANGE));
	return 0;
}

static const hwmon_ops tmp421_hwmon_ops={
	.read=tmp421_read,
};

static unsigned tmp421_channel_count(
	i2c_client*client,const i2c_device_id*id
){
	if(client&&client->of_match&&client->of_match->data)
		return (unsigned)(uintptr_t)client->of_match->data;
	if(id)return (unsigned)id->driver_data;
	return 0;
}

static int tmp421_probe(i2c_client*client,const i2c_device_id*id){
	tmp421_data*data;
	unsigned channel_count;
	int r;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))return ENOTSUP;
	channel_count=tmp421_channel_count(client,id);
	if(unlikely(channel_count<2U||channel_count>TMP421_MAX_CHANNELS))return ENODEV;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	data->channel_count=channel_count;
	for(unsigned channel=0;channel<channel_count;channel++)
		data->channels[channel]=(hwmon_channel_info){
			.type=HWMON_SENSOR_TEMPERATURE,
			.number=channel+1U,
			.label=tmp421_labels[channel],
		};
	snprintf(data->name,sizeof(data->name),"tmp421-%d-%02x",client->adapter->nr,client->addr);
	data->dev=(device){
		.id="tmp421",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	data->hwmon=(hwmon_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&tmp421_hwmon_ops,
		.channel_info=data->channels,
		.channel_count=channel_count,
		.private=data,
	};
	client->data=data;
	if((r=hwmon_device_register(&data->hwmon))!=0){
		client->data=NULL;
		free(data);
		return r;
	}
	dev_info(&data->dev,"TMP421 family temperature sensor at 0x%02x with %u channels",client->addr,channel_count);
	return 0;
}

static int tmp421_remove(i2c_client*client){
	tmp421_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=hwmon_device_unregister(&data->hwmon))!=0)return r;
	client->data=NULL;
	free(data);
	return 0;
}

static const i2c_device_id tmp421_ids[]={
	{"tmp421",2},
	{"tmp422",3},
	{"tmp423",4},
	{"tmp441",2},
	{"tmp442",3},
	{{0},0},
};

static const of_match tmp421_of_matches[]={
	{"ti,tmp421",(const void*)(uintptr_t)2},
	{"ti,tmp422",(const void*)(uintptr_t)3},
	{"ti,tmp423",(const void*)(uintptr_t)4},
	{"ti,tmp441",(const void*)(uintptr_t)2},
	{"ti,tmp442",(const void*)(uintptr_t)3},
	{NULL,NULL},
};

static i2c_driver tmp421_driver={
	.name="tmp421",
	.id_table=tmp421_ids,
	.of_match_table=tmp421_of_matches,
	.probe=tmp421_probe,
	.remove=tmp421_remove,
};

static void tmp421_init(void){
	int r=i2c_register_driver(&tmp421_driver);
	if(r&&r!=EEXIST)log_warn("TMP421 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(tmp421_init);

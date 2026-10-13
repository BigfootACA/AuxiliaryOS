/* SPDX-License-Identifier: GPL-2.0-only */
/* SMSC EMC1403 family temperature sensor. */

#define TAG "emc1403"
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

#define EMC1403_MAX_CHANNELS 4U

typedef struct emc1403_variant{
	unsigned channels;
	bool signed_temperature;
}emc1403_variant;

typedef struct emc1403_data{
	i2c_client*client;
	device dev;
	hwmon_device hwmon;
	hwmon_channel_info channels[EMC1403_MAX_CHANNELS];
	const emc1403_variant*variant;
	char name[64];
}emc1403_data;

static const emc1403_variant emc1402_variant={.channels=2};
static const emc1403_variant emc1403_variant_data={.channels=3};
static const emc1403_variant emc1404_variant={.channels=4};
static const emc1403_variant emc1428_variant={.channels=4,.signed_temperature=true};

static const uint8_t emc1403_temp_high[EMC1403_MAX_CHANNELS]={0x00,0x01,0x23,0x2a};
static const uint8_t emc1403_temp_low[EMC1403_MAX_CHANNELS]={0x29,0x10,0x24,0x2b};
static const char*emc1403_labels[EMC1403_MAX_CHANNELS]={
	"temp1","temp2","temp3","temp4",
};

static int emc1403_read_reg(emc1403_data*data,uint8_t reg,uint8_t*value){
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

static int emc1403_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	emc1403_data*data=hwmon?hwmon->private:NULL;
	uint8_t high,low;
	int32_t raw;
	int r;
	if(unlikely(!data||!data->variant||!value||channel>=data->variant->channels))return EINVAL;
	if((r=emc1403_read_reg(data,emc1403_temp_high[channel],&high))!=0)return r;
	if((r=emc1403_read_reg(data,emc1403_temp_low[channel],&low))!=0)return r;
	raw=((int32_t)high<<3)|(low>>5);
	if(data->variant->signed_temperature&&raw&BIT(9))raw-=BIT(10);
	*value=(int64_t)raw*125;
	return 0;
}

static const hwmon_ops emc1403_hwmon_ops={
	.read=emc1403_read,
};

static int emc1403_probe(i2c_client*client,const i2c_device_id*id){
	emc1403_data*data;
	const emc1403_variant*variant;
	int r;
	if(unlikely(!client||client->data||!client->adapter||!id))return EINVAL;
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))return ENOTSUP;
	variant=(const emc1403_variant*)(uintptr_t)id->driver_data;
	if(unlikely(!variant||variant->channels<2U||variant->channels>EMC1403_MAX_CHANNELS))return ENODEV;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	data->variant=variant;
	for(unsigned channel=0;channel<variant->channels;channel++)
		data->channels[channel]=(hwmon_channel_info){
			.type=HWMON_SENSOR_TEMPERATURE,
			.number=channel+1U,
			.label=emc1403_labels[channel],
		};
	snprintf(data->name,sizeof(data->name),"emc1403-%d-%02x",client->adapter->nr,client->addr);
	data->dev=(device){
		.id="emc1403",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	data->hwmon=(hwmon_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&emc1403_hwmon_ops,
		.channel_info=data->channels,
		.channel_count=variant->channels,
		.private=data,
	};
	client->data=data;
	if((r=hwmon_device_register(&data->hwmon))!=0){
		client->data=NULL;
		free(data);
		return r;
	}
	dev_info(&data->dev,"EMC1403 family temperature sensor at 0x%02x with %u channels",client->addr,variant->channels);
	return 0;
}

static int emc1403_remove(i2c_client*client){
	emc1403_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=hwmon_device_unregister(&data->hwmon))!=0)return r;
	client->data=NULL;
	free(data);
	return 0;
}

#define EMC1403_ID(_name,_variant) {_name,(uintptr_t)&(_variant)}
static const i2c_device_id emc1403_ids[]={
	EMC1403_ID("emc1402",emc1402_variant),
	EMC1403_ID("emc1403",emc1403_variant_data),
	EMC1403_ID("emc1404",emc1404_variant),
	EMC1403_ID("emc1412",emc1402_variant),
	EMC1403_ID("emc1413",emc1403_variant_data),
	EMC1403_ID("emc1414",emc1404_variant),
	EMC1403_ID("emc1422",emc1402_variant),
	EMC1403_ID("emc1423",emc1403_variant_data),
	EMC1403_ID("emc1424",emc1404_variant),
	EMC1403_ID("emc1428",emc1428_variant),
	EMC1403_ID("emc1438",emc1428_variant),
	EMC1403_ID("emc1442",emc1402_variant),
	{{0},0},
};

static i2c_driver emc1403_driver={
	.name="emc1403",
	.id_table=emc1403_ids,
	.probe=emc1403_probe,
	.remove=emc1403_remove,
};

static void emc1403_init(void){
	int r=i2c_register_driver(&emc1403_driver);
	if(r&&r!=EEXIST)log_warn("EMC1403 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(emc1403_init);

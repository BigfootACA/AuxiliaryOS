/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Texas Instruments TMP105 temperature sensor. */

#define TAG "tmp105"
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

#define TMP105_TEMP_REG 0x00U

typedef struct tmp105_data{
	i2c_client*client;
	device dev;
	hwmon_device hwmon;
	char name[64];
}tmp105_data;

static const hwmon_channel_info tmp105_channel={
	.type=HWMON_SENSOR_TEMPERATURE,
	.number=1,
	.label="temp1",
};

static int tmp105_read_word(tmp105_data*data,uint16_t*value){
	uint8_t command=TMP105_TEMP_REG;
	uint8_t bytes[2];
	i2c_msg msgs[2];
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
		.len=sizeof(bytes),
		.buf=bytes,
	};
	r=i2c_transfer(data->client->adapter,msgs,ARRAY_SIZE(msgs),&done);
	if(r)return r;
	if(unlikely(done!=ARRAY_SIZE(msgs)))return EIO;
	*value=(uint16_t)(((uint16_t)bytes[0]<<8)|bytes[1]);
	return 0;
}

static int tmp105_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	tmp105_data*data=hwmon?hwmon->private:NULL;
	uint16_t raw;
	int r;
	if(unlikely(!data||!value||channel))return EINVAL;
	if((r=tmp105_read_word(data,&raw))!=0)return r;
	*value=((int64_t)(int16_t)raw>>4)*625/10;
	return 0;
}

static const hwmon_ops tmp105_hwmon_ops={
	.read=tmp105_read,
};

static int tmp105_probe(i2c_client*client,const i2c_device_id*id){
	tmp105_data*data;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))return ENOTSUP;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	snprintf(data->name,sizeof(data->name),"tmp105-%d-%02x",client->adapter->nr,client->addr);
	data->dev=(device){
		.id="tmp105",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	data->hwmon=(hwmon_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&tmp105_hwmon_ops,
		.channel_info=&tmp105_channel,
		.channel_count=1,
		.private=data,
	};
	client->data=data;
	if((r=hwmon_device_register(&data->hwmon))!=0){
		client->data=NULL;
		free(data);
		return r;
	}
	dev_info(&data->dev,"TMP105 temperature sensor at 0x%02x",client->addr);
	return 0;
}

static int tmp105_remove(i2c_client*client){
	tmp105_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=hwmon_device_unregister(&data->hwmon))!=0)return r;
	client->data=NULL;
	free(data);
	return 0;
}

static const i2c_device_id tmp105_ids[]={
	{"tmp105",0},
	{{0},0},
};

static const of_match tmp105_of_matches[]={
	{"ti,tmp105",NULL},
	{NULL,NULL},
};

static i2c_driver tmp105_driver={
	.name="tmp105",
	.id_table=tmp105_ids,
	.of_match_table=tmp105_of_matches,
	.probe=tmp105_probe,
	.remove=tmp105_remove,
};

static void tmp105_init(void){
	int r=i2c_register_driver(&tmp105_driver);
	if(r&&r!=EEXIST)log_warn("TMP105 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(tmp105_init);

/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Analog Devices ADM1272 digital power monitor. */

#define TAG "adm1272"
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

#define ADM1272_PMON_CONFIG 0xd4U
#define ADM1272_VRANGE BIT(5)
#define ADM1272_IRANGE BIT(0)
#define ADM1272_VIN_EN BIT(2)
#define ADM1272_VOUT_EN BIT(1)
#define ADM1272_TEMP1_EN BIT(3)
#define ADM1272_TSFILT BIT(15)
#define ADM1272_DEFAULT_CONFIG (ADM1272_VOUT_EN|ADM1272_TEMP1_EN|ADM1272_TSFILT)

typedef enum adm1272_channel_kind{
	ADM1272_VOLTAGE_IN,
	ADM1272_VOLTAGE_OUT,
	ADM1272_CURRENT_OUT,
	ADM1272_POWER_IN,
	ADM1272_TEMPERATURE,
}adm1272_channel_kind;

typedef struct adm1272_channel{
	adm1272_channel_kind kind;
	uint8_t command;
	int16_t m;
	int16_t b;
	int8_t exponent;
}adm1272_channel;

typedef struct adm1272_data{
	i2c_client*client;
	device dev;
	pmbus_device pmbus;
	hwmon_device hwmon;
	hwmon_channel_info channels[5];
	adm1272_channel channel_data[5];
	char labels[5][16];
	char name[64];
	size_t channel_count;
}adm1272_data;

static int64_t adm1272_convert(const adm1272_channel*channel,uint16_t raw){
	int64_t value=(int16_t)raw;
	int exponent=-channel->exponent;
	int64_t offset=(int64_t)channel->b*1000;
	bool power=channel->kind==ADM1272_POWER_IN;
	/* PMBus hwmon values are mV, mA, mC, and uW respectively. */
	if(power){
		exponent+=6;
		offset*=1000;
	}else exponent+=3;
	value=pmbus_scale_decimal(value,exponent);
	if(offset<0&&value>INT64_MAX+offset)return INT64_MAX;
	if(offset>0&&value<INT64_MIN+offset)return INT64_MIN;
	value-=offset;
	if(!channel->m)return 0;
	if(value==INT64_MIN&&channel->m==-1)return INT64_MAX;
	return value/channel->m;
}

static int adm1272_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	adm1272_data*data=hwmon?hwmon->private:NULL;
	adm1272_channel*item;
	uint16_t raw;
	int r;
	if(unlikely(!data||!value||channel>=data->channel_count))return EINVAL;
	item=&data->channel_data[channel];
	if((r=mutex_lock(&data->pmbus.lock))!=0)return r;
	if((r=pmbus_set_page(&data->pmbus,0))==0)
		r=pmbus_read_word(&data->pmbus,item->command,&raw);
	if(!r)*value=adm1272_convert(item,raw);
	mutex_unlock(&data->pmbus.lock);
	return r;
}

static const hwmon_ops adm1272_hwmon_ops={
	.read=adm1272_read,
};

static void adm1272_add_channel(
	adm1272_data*data,adm1272_channel_kind kind,uint8_t command,
	int16_t m,int16_t b,int8_t exponent,const char*label
){
	size_t index=data->channel_count++;
	data->channel_data[index]=(adm1272_channel){
		.kind=kind,.command=command,.m=m,.b=b,.exponent=exponent,
	};
	strncpy(data->labels[index],label,sizeof(data->labels[index])-1U);
	data->channels[index]=(hwmon_channel_info){
		.type=kind==ADM1272_VOLTAGE_IN||kind==ADM1272_VOLTAGE_OUT?
			HWMON_SENSOR_VOLTAGE:
			kind==ADM1272_CURRENT_OUT?HWMON_SENSOR_CURRENT:
			kind==ADM1272_POWER_IN?HWMON_SENSOR_POWER:HWMON_SENSOR_TEMPERATURE,
		.number=(unsigned)index+1U,
		.label=data->labels[index],
	};
}

static int adm1272_probe(i2c_client*client,const i2c_device_id*id){
	adm1272_data*data;
	uint16_t config;
	uint32_t functions;
	int16_t v_m,c_m,p_m,t_m;
	int16_t v_b,c_b,p_b,t_b;
	int8_t v_r,c_r,p_r,t_r;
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
	if(!r)r=pmbus_read_word(&data->pmbus,ADM1272_PMON_CONFIG,&config);
	if(!r&&(config&ADM1272_DEFAULT_CONFIG)!=ADM1272_DEFAULT_CONFIG){
		config|=ADM1272_DEFAULT_CONFIG;
		r=pmbus_write_word(&data->pmbus,ADM1272_PMON_CONFIG,config);
	}
	mutex_unlock(&data->pmbus.lock);
	if(r)goto fail;
	if(config&ADM1272_VRANGE){
		v_m=4062,v_b=0,v_r=-2;
		p_m=21071,p_b=0,p_r=-3;
	}else{
		v_m=6770,v_b=0,v_r=-2;
		p_m=3512,p_b=0,p_r=-2;
	}
	if(config&ADM1272_IRANGE){
		c_m=663,c_b=20480,c_r=-1;
		if(config&ADM1272_VRANGE)p_m=10535,p_r=-3;
		else p_m=17561,p_r=-3;
	}else{
		c_m=1326,c_b=20480,c_r=-1;
	}
	t_m=42,t_b=31871,t_r=-1;
	if(config&ADM1272_VIN_EN)
		adm1272_add_channel(data,ADM1272_VOLTAGE_IN,PMBUS_READ_VIN,v_m,v_b,v_r,"vin");
	adm1272_add_channel(data,ADM1272_VOLTAGE_OUT,PMBUS_READ_VOUT,v_m,v_b,v_r,"vout");
	adm1272_add_channel(data,ADM1272_CURRENT_OUT,PMBUS_READ_IOUT,c_m,c_b,c_r,"iout");
	adm1272_add_channel(data,ADM1272_POWER_IN,PMBUS_READ_PIN,p_m,p_b,p_r,"pin");
	adm1272_add_channel(data,ADM1272_TEMPERATURE,PMBUS_READ_TEMPERATURE_1,t_m,t_b,t_r,"temp");
	snprintf(data->name,sizeof(data->name),"adm1272-%d-%02x",client->adapter->nr,client->addr);
	data->dev=(device){
		.id="adm1272",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	data->hwmon=(hwmon_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&adm1272_hwmon_ops,
		.channel_info=data->channels,
		.channel_count=data->channel_count,
		.private=data,
	};
	client->data=data;
	if((r=hwmon_device_register(&data->hwmon))!=0){
		client->data=NULL;
		goto fail;
	}
	dev_info(&data->dev,"ADM1272 power monitor at 0x%02x with %u channels",client->addr,(unsigned)data->channel_count);
	return 0;
fail:
	free(data);
	return r;
}

static int adm1272_remove(i2c_client*client){
	adm1272_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=hwmon_device_unregister(&data->hwmon))!=0)return r;
	client->data=NULL;
	free(data);
	return 0;
}

static const i2c_device_id adm1272_ids[]={
	{"adm1272",0},
	{{0},0},
};

static const of_match adm1272_of_matches[]={
	{"adi,adm1272",NULL},
	{NULL,NULL},
};

static i2c_driver adm1272_driver={
	.name="adm1272",
	.id_table=adm1272_ids,
	.of_match_table=adm1272_of_matches,
	.probe=adm1272_probe,
	.remove=adm1272_remove,
};

static void adm1272_init(void){
	int r=i2c_register_driver(&adm1272_driver);
	if(r&&r!=EEXIST)log_warn("ADM1272 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(adm1272_init);

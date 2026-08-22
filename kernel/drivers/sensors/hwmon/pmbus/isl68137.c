/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Renesas ISL68137/RAA DMPVR2 PMBus voltage regulators. */

#define TAG "isl68137"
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

#define ISL68137_MAX_PAGES 3U
#define ISL68137_MAX_CHANNELS 27U

typedef enum isl68137_variant{
	ISL68137_1_2RAIL,
	ISL68137_2_1RAIL,
	ISL68137_2_2RAIL,
	ISL68137_2_2RAIL_NONTC,
	ISL68137_2_2RAIL_PMBUS,
	ISL68137_2_3RAIL,
	ISL68137_2_HV,
}isl68137_variant;

typedef enum isl68137_channel_kind{
	ISL68137_VOLTAGE_IN,
	ISL68137_VOLTAGE_OUT,
	ISL68137_CURRENT_IN,
	ISL68137_CURRENT_OUT,
	ISL68137_POWER_IN,
	ISL68137_POWER_OUT,
	ISL68137_TEMPERATURE,
}isl68137_channel_kind;

typedef struct isl68137_channel{
	isl68137_channel_kind kind;
	uint8_t page;
	uint8_t command;
	bool linear;
	int16_t m;
	int16_t b;
	int8_t exponent;
}isl68137_channel;

typedef struct isl68137_data{
	i2c_client*client;
	device dev;
	pmbus_device pmbus;
	hwmon_device hwmon;
	isl68137_channel channels[ISL68137_MAX_CHANNELS];
	hwmon_channel_info channel_info[ISL68137_MAX_CHANNELS];
	char labels[ISL68137_MAX_CHANNELS][16];
	char name[64];
	size_t channel_count;
	unsigned pages;
	int8_t vout_exponent;
	isl68137_variant variant;
}isl68137_data;

static int64_t isl68137_direct(const isl68137_channel*channel,uint16_t raw){
	int64_t value=(int16_t)raw;
	int exponent=-channel->exponent;
	int64_t offset=(int64_t)channel->b*1000;
	bool power=channel->kind==ISL68137_POWER_IN||channel->kind==ISL68137_POWER_OUT;
	if(power)exponent+=6,offset*=1000;
	else exponent+=3;
	value=pmbus_scale_decimal(value,exponent);
	if(offset<0&&value>INT64_MAX+offset)return INT64_MAX;
	if(offset>0&&value<INT64_MIN+offset)return INT64_MIN;
	value-=offset;
	if(!channel->m)return 0;
	if(value==INT64_MIN&&channel->m==-1)return INT64_MAX;
	return value/channel->m;
}

static int isl68137_linear(
	const isl68137_data*data,const isl68137_channel*channel,
	uint16_t raw,int64_t*value
){
	int64_t converted;
	int r;
	if(channel->kind==ISL68137_VOLTAGE_OUT)
		r=pmbus_linear16_to_micro(raw,data->vout_exponent,&converted);
	else r=pmbus_linear11_to_micro(raw,&converted);
	if(r)return r;
	if(channel->kind!=ISL68137_POWER_IN&&channel->kind!=ISL68137_POWER_OUT)
		converted/=1000;
	*value=converted;
	return 0;
}

static int isl68137_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	isl68137_data*data=hwmon?hwmon->private:NULL;
	isl68137_channel*item;
	uint16_t raw;
	int r;
	if(unlikely(!data||!value||channel>=data->channel_count))return EINVAL;
	item=&data->channels[channel];
	if((r=mutex_lock(&data->pmbus.lock))!=0)return r;
	if((r=pmbus_set_page(&data->pmbus,item->page))==0)
		r=pmbus_read_word(&data->pmbus,item->command,&raw);
	if(!r){
		if(item->linear)r=isl68137_linear(data,item,raw,value);
		else *value=isl68137_direct(item,raw);
	}
	mutex_unlock(&data->pmbus.lock);
	return r;
}

static const hwmon_ops isl68137_hwmon_ops={
	.read=isl68137_read,
};

static void isl68137_add_channel(
	isl68137_data*data,isl68137_channel_kind kind,uint8_t page,
	uint8_t command,bool linear,int16_t m,int16_t b,int8_t exponent,
	const char*prefix
){
	size_t index=data->channel_count++;
	isl68137_channel*item=&data->channels[index];
	item->kind=kind,item->page=page,item->command=command,item->linear=linear;
	item->m=m,item->b=b,item->exponent=exponent;
	snprintf(data->labels[index],sizeof(data->labels[index]),"%s%u",prefix,(unsigned)page+1U);
	data->channel_info[index]=(hwmon_channel_info){
		.type=kind==ISL68137_VOLTAGE_IN||kind==ISL68137_VOLTAGE_OUT?
			HWMON_SENSOR_VOLTAGE:
			kind==ISL68137_CURRENT_IN||kind==ISL68137_CURRENT_OUT?
			HWMON_SENSOR_CURRENT:
			kind==ISL68137_POWER_IN||kind==ISL68137_POWER_OUT?
			HWMON_SENSOR_POWER:HWMON_SENSOR_TEMPERATURE,
		.number=(unsigned)index+1U,
		.label=data->labels[index],
	};
}

static void isl68137_add_direct_channels(isl68137_data*data,unsigned page){
	bool linear=data->variant==ISL68137_2_2RAIL_PMBUS;
	int16_t vin_m=1,vin_b=0,iin_m=1,iin_b=0;
	int8_t vin_r=2,iin_r=2;
	int16_t vout_m=1,vout_b=0,iout_m=1,iout_b=0;
	int16_t pin_m=1,pin_b=0,pout_m=1,pout_b=0,temp_m=1,temp_b=0;
	int8_t vout_r=3,iout_r=1,pin_r=0,pout_r=0,temp_r=0;
	if(data->variant==ISL68137_2_HV){
		vin_r=1,vout_m=2,vout_r=2,iin_m=2,iout_m=1,pin_m=2,pout_m=1,pin_r=-1;
	}
	if(data->variant==ISL68137_2_2RAIL_PMBUS)vin_r=0,iin_r=0,vout_r=0,iout_r=0,pin_r=0,pout_r=0,temp_r=0;
	if(page==0){
		isl68137_add_channel(data,ISL68137_VOLTAGE_IN,(uint8_t)page,PMBUS_READ_VIN,linear,vin_m,vin_b,vin_r,"vin");
		isl68137_add_channel(data,ISL68137_POWER_IN,(uint8_t)page,PMBUS_READ_PIN,linear,pin_m,pin_b,pin_r,"pin");
	}
	isl68137_add_channel(data,ISL68137_CURRENT_IN,(uint8_t)page,PMBUS_READ_IIN,linear,iin_m,iin_b,iin_r,"iin");
	isl68137_add_channel(data,ISL68137_VOLTAGE_OUT,(uint8_t)page,PMBUS_READ_VOUT,linear,vout_m,vout_b,vout_r,"vout");
	isl68137_add_channel(data,ISL68137_CURRENT_OUT,(uint8_t)page,PMBUS_READ_IOUT,linear,iout_m,iout_b,iout_r,"iout");
	isl68137_add_channel(data,ISL68137_POWER_OUT,(uint8_t)page,PMBUS_READ_POUT,linear,pout_m,pout_b,pout_r,"pout");
	isl68137_add_channel(data,ISL68137_TEMPERATURE,(uint8_t)page,PMBUS_READ_TEMPERATURE_1,linear,temp_m,temp_b,temp_r,"temp");
	if(page==0||data->variant!=ISL68137_2_1RAIL)
		isl68137_add_channel(data,ISL68137_TEMPERATURE,(uint8_t)page,PMBUS_READ_TEMPERATURE_3,linear,temp_m,temp_b,temp_r,"temp3");
	if(page==0&&data->variant!=ISL68137_2_2RAIL_NONTC)
		isl68137_add_channel(data,ISL68137_TEMPERATURE,(uint8_t)page,PMBUS_READ_TEMPERATURE_2,linear,temp_m,temp_b,temp_r,"temp2");
}

static int isl68137_probe(i2c_client*client,const i2c_device_id*id){
	isl68137_data*data;
	uint8_t mode;
	uint32_t functions;
	uintptr_t match_data;
	int r;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	functions=i2c_get_functionality(client->adapter);
	if(unlikely((functions&(I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA))!=
		(I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA)))return ENOTSUP;
	if(client->of_match)match_data=(uintptr_t)client->of_match->data;
	else if(id)match_data=id->driver_data;
	else return ENODEV;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	data->variant=(isl68137_variant)match_data;
	data->pages=data->variant==ISL68137_1_2RAIL?2U:
		data->variant==ISL68137_2_1RAIL||data->variant==ISL68137_2_HV?1U:
		data->variant==ISL68137_2_2RAIL||data->variant==ISL68137_2_2RAIL_NONTC||
		data->variant==ISL68137_2_2RAIL_PMBUS?2U:3U;
	data->vout_exponent=-9;
	if((r=pmbus_init(&data->pmbus,client))!=0)goto fail;
	if((r=mutex_lock(&data->pmbus.lock))!=0)goto fail;
	r=pmbus_set_page(&data->pmbus,0);
	if(!r)r=pmbus_read_byte(&data->pmbus,PMBUS_VOUT_MODE,&mode);
	mutex_unlock(&data->pmbus.lock);
	if(!r){
		int exponent=mode&0x1f;
		if(exponent&0x10)exponent|=~0x1f;
		data->vout_exponent=(int8_t)exponent;
	}
	if(r&&data->variant==ISL68137_2_2RAIL_PMBUS)goto fail;
	for(unsigned page=0;page<data->pages;page++)isl68137_add_direct_channels(data,page);
	snprintf(data->name,sizeof(data->name),"isl68137-%d-%02x",client->adapter->nr,client->addr);
	data->dev=(device){
		.id="isl68137",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	data->hwmon=(hwmon_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&isl68137_hwmon_ops,
		.channel_info=data->channel_info,
		.channel_count=data->channel_count,
		.private=data,
	};
	client->data=data;
	if((r=hwmon_device_register(&data->hwmon))!=0){
		client->data=NULL;
		goto fail;
	}
	dev_info(&data->dev,"ISL68137 family regulator at 0x%02x with %u channels",client->addr,(unsigned)data->channel_count);
	return 0;
fail:
	free(data);
	return r;
}

static int isl68137_remove(i2c_client*client){
	isl68137_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=hwmon_device_unregister(&data->hwmon))!=0)return r;
	client->data=NULL;
	free(data);
	return 0;
}

#define ISL68137_ID(_name,_variant) {_name,_variant}
static const i2c_device_id isl68137_ids[]={
	ISL68137_ID("isl68137",ISL68137_1_2RAIL),
	ISL68137_ID("isl68220",ISL68137_2_2RAIL),
	ISL68137_ID("isl68221",ISL68137_2_3RAIL),
	ISL68137_ID("isl68222",ISL68137_2_2RAIL),
	ISL68137_ID("isl68223",ISL68137_2_2RAIL),
	ISL68137_ID("isl68224",ISL68137_2_3RAIL),
	ISL68137_ID("isl68225",ISL68137_2_2RAIL),
	ISL68137_ID("isl68226",ISL68137_2_3RAIL),
	ISL68137_ID("isl68227",ISL68137_2_1RAIL),
	ISL68137_ID("isl68229",ISL68137_2_3RAIL),
	ISL68137_ID("isl68233",ISL68137_2_2RAIL),
	ISL68137_ID("isl68239",ISL68137_2_3RAIL),
	ISL68137_ID("isl69222",ISL68137_2_2RAIL),
	ISL68137_ID("isl69223",ISL68137_2_3RAIL),
	ISL68137_ID("isl69224",ISL68137_2_2RAIL),
	ISL68137_ID("isl69225",ISL68137_2_2RAIL),
	ISL68137_ID("isl69227",ISL68137_2_3RAIL),
	ISL68137_ID("isl69228",ISL68137_2_2RAIL),
	ISL68137_ID("isl69234",ISL68137_2_2RAIL),
	ISL68137_ID("isl69236",ISL68137_2_2RAIL),
	ISL68137_ID("isl69239",ISL68137_2_2RAIL),
	ISL68137_ID("isl69242",ISL68137_2_2RAIL),
	ISL68137_ID("isl69243",ISL68137_2_1RAIL),
	ISL68137_ID("isl69247",ISL68137_2_2RAIL),
	ISL68137_ID("isl69248",ISL68137_2_2RAIL),
	ISL68137_ID("isl69254",ISL68137_2_2RAIL),
	ISL68137_ID("isl69255",ISL68137_2_2RAIL),
	ISL68137_ID("isl69256",ISL68137_2_2RAIL),
	ISL68137_ID("isl69259",ISL68137_2_2RAIL),
	ISL68137_ID("isl69260",ISL68137_2_2RAIL),
	ISL68137_ID("isl69268",ISL68137_2_2RAIL),
	ISL68137_ID("isl69269",ISL68137_2_3RAIL),
	ISL68137_ID("isl69298",ISL68137_2_2RAIL),
	ISL68137_ID("raa228000",ISL68137_2_HV),
	ISL68137_ID("raa228004",ISL68137_2_HV),
	ISL68137_ID("raa228006",ISL68137_2_HV),
	ISL68137_ID("raa228228",ISL68137_2_2RAIL_NONTC),
	ISL68137_ID("raa228244",ISL68137_2_2RAIL_NONTC),
	ISL68137_ID("raa228246",ISL68137_2_2RAIL_NONTC),
	ISL68137_ID("raa228942",ISL68137_2_2RAIL_NONTC),
	ISL68137_ID("raa228943",ISL68137_2_2RAIL_NONTC),
	ISL68137_ID("raa229001",ISL68137_2_2RAIL),
	ISL68137_ID("raa229004",ISL68137_2_2RAIL),
	ISL68137_ID("raa229141",ISL68137_2_2RAIL_PMBUS),
	ISL68137_ID("raa229621",ISL68137_2_2RAIL),
	{{0},0},
};

static const of_match isl68137_of_matches[]={
	{"isil,isl68137",(const void*)(uintptr_t)ISL68137_1_2RAIL},
	{"renesas,isl68220",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl68221",(const void*)(uintptr_t)ISL68137_2_3RAIL},
	{"renesas,isl68222",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl68223",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl68224",(const void*)(uintptr_t)ISL68137_2_3RAIL},
	{"renesas,isl68225",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl68226",(const void*)(uintptr_t)ISL68137_2_3RAIL},
	{"renesas,isl68227",(const void*)(uintptr_t)ISL68137_2_1RAIL},
	{"renesas,isl68229",(const void*)(uintptr_t)ISL68137_2_3RAIL},
	{"renesas,isl68233",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl68239",(const void*)(uintptr_t)ISL68137_2_3RAIL},
	{"renesas,isl69222",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69223",(const void*)(uintptr_t)ISL68137_2_3RAIL},
	{"renesas,isl69224",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69225",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69227",(const void*)(uintptr_t)ISL68137_2_3RAIL},
	{"renesas,isl69228",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69234",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69236",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69239",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69242",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69243",(const void*)(uintptr_t)ISL68137_2_1RAIL},
	{"renesas,isl69247",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69248",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69254",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69255",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69256",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69259",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"isil,isl69260",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,isl69268",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"isil,isl69269",(const void*)(uintptr_t)ISL68137_2_3RAIL},
	{"renesas,isl69298",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,raa228000",(const void*)(uintptr_t)ISL68137_2_HV},
	{"renesas,raa228004",(const void*)(uintptr_t)ISL68137_2_HV},
	{"renesas,raa228006",(const void*)(uintptr_t)ISL68137_2_HV},
	{"renesas,raa228228",(const void*)(uintptr_t)ISL68137_2_2RAIL_NONTC},
	{"renesas,raa228244",(const void*)(uintptr_t)ISL68137_2_2RAIL_NONTC},
	{"renesas,raa228246",(const void*)(uintptr_t)ISL68137_2_2RAIL_NONTC},
	{"renesas,raa228942",(const void*)(uintptr_t)ISL68137_2_2RAIL_NONTC},
	{"renesas,raa228943",(const void*)(uintptr_t)ISL68137_2_2RAIL_NONTC},
	{"renesas,raa229001",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,raa229004",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{"renesas,raa229621",(const void*)(uintptr_t)ISL68137_2_2RAIL},
	{NULL,NULL},
};

#undef ISL68137_ID

static i2c_driver isl68137_driver={
	.name="isl68137",
	.id_table=isl68137_ids,
	.of_match_table=isl68137_of_matches,
	.probe=isl68137_probe,
	.remove=isl68137_remove,
};

static void isl68137_init(void){
	int r=i2c_register_driver(&isl68137_driver);
	if(r&&r!=EEXIST)log_warn("ISL68137 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(isl68137_init);

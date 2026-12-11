/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Infineon DPS310 pressure and temperature sensor. */

#define TAG "dps310"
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
#include<kernel/core/kernel.h>
#include<kernel/connections/i2c.h>
#include<kernel/sensors/hwmon.h>
#include<kernel/sensors/sensor.h>

#define DPS310_MAX_TRANSFER 18U
#define DPS310_PRS_BASE 0x00U
#define DPS310_TMP_BASE 0x03U
#define DPS310_PRS_CFG 0x06U
#define DPS310_TMP_CFG 0x07U
#define DPS310_MEAS_CFG 0x08U
#define DPS310_CFG_REG 0x09U
#define DPS310_RESET 0x0cU
#define DPS310_COEF_BASE 0x10U
#define DPS310_TMP_EXT 0x80U
#define DPS310_PRS_RDY BIT(4)
#define DPS310_TMP_RDY BIT(5)
#define DPS310_COEF_RDY BIT(7)
#define DPS310_PRS_EN BIT(0)
#define DPS310_TEMP_EN BIT(1)
#define DPS310_BACKGROUND BIT(2)
#define DPS310_RESET_MAGIC 0x09U
#define DPS310_READY_TIMEOUT_MS 1000U
#define DPS310_COEF_TIMEOUT_MS 100U

static const int32_t dps310_scale_factors[]={
	524288,1572864,3670016,7864320,253952,516096,1040384,2088960,
};

typedef struct dps310_data{
	i2c_client*client;
	device dev;
	hwmon_device hwmon;
	struct sensor_device sensor;
	hwmon_channel_info channels[2];
	int32_t c0,c1,c00,c10,c20,c30,c01,c11,c21;
	int32_t pressure_raw,temp_raw;
	int32_t pressure_scale,temp_scale;
	char name[64];
}dps310_data;

static int dps310_transfer(dps310_data*data,uint8_t reg,uint8_t*buffer,size_t length,bool write){
	i2c_msg msg[2];
	uint8_t command[1];
	int done,r;
	if(unlikely(!data||!data->client||!data->client->adapter||!buffer||!length||length>DPS310_MAX_TRANSFER))return EINVAL;
	command[0]=reg;
	msg[0]=(i2c_msg){
		.addr=data->client->addr,
		.flags=data->client->flags&I2C_M_TEN,
		.len=(uint16_t)(write?length+1U:1U),
		.buf=command,
	};
	if(write){
		uint8_t payload[DPS310_MAX_TRANSFER+1U];
		memcpy(payload+1,buffer,length);
		payload[0]=reg;
		msg[0].buf=payload;
		r=i2c_transfer(data->client->adapter,msg,1,&done);
		if(r)return r;
		if(unlikely(done!=1))return EIO;
		return 0;
	}
	msg[1]=(i2c_msg){
		.addr=data->client->addr,
		.flags=(data->client->flags&I2C_M_TEN)|I2C_M_RD,
		.len=(uint16_t)length,
		.buf=buffer,
	};
	r=i2c_transfer(data->client->adapter,msg,ARRAY_SIZE(msg),&done);
	if(r)return r;
	if(unlikely(done!=ARRAY_SIZE(msg)))return EIO;
	return 0;
}

static int dps310_read_reg(dps310_data*data,uint8_t reg,uint8_t*value){
	return dps310_transfer(data,reg,value,1,false);
}

static int dps310_write_reg(dps310_data*data,uint8_t reg,uint8_t value){
	return dps310_transfer(data,reg,&value,1,true);
}

static int32_t dps310_sign_extend(uint32_t value,unsigned bits){
	uint32_t mask=(uint32_t)BIT(bits-1U);
	return (int32_t)((value^mask)-mask);
}

static int dps310_read_coefficients(dps310_data*data){
	uint8_t coef[18];
	uint32_t value;
	int r;
	if((r=dps310_transfer(data,DPS310_COEF_BASE,coef,sizeof(coef),false))!=0)return r;
	value=((uint32_t)coef[0]<<4)|(coef[1]>>4);
	data->c0=dps310_sign_extend(value,12);
	value=((uint32_t)(coef[1]&0x0fU)<<8)|coef[2];
	data->c1=dps310_sign_extend(value,12);
	value=((uint32_t)coef[3]<<12)|((uint32_t)coef[4]<<4)|(coef[5]>>4);
	data->c00=dps310_sign_extend(value,20);
	value=((uint32_t)(coef[5]&0x0fU)<<16)|((uint32_t)coef[6]<<8)|coef[7];
	data->c10=dps310_sign_extend(value,20);
	data->c01=dps310_sign_extend(((uint32_t)coef[8]<<8)|coef[9],16);
	data->c11=dps310_sign_extend(((uint32_t)coef[10]<<8)|coef[11],16);
	data->c20=dps310_sign_extend(((uint32_t)coef[12]<<8)|coef[13],16);
	data->c21=dps310_sign_extend(((uint32_t)coef[14]<<8)|coef[15],16);
	data->c30=dps310_sign_extend(((uint32_t)coef[16]<<8)|coef[17],16);
	return 0;
}

static int dps310_wait_ready(dps310_data*data,uint8_t bit,uint64_t timeout_ms){
	uint8_t status;
	int r;
	for(uint64_t elapsed=0;elapsed<timeout_ms;elapsed++){
		if((r=dps310_read_reg(data,DPS310_MEAS_CFG,&status))!=0)return r;
		if(status&bit)return 0;
		usleep(1000);
	}
	return ETIMEDOUT;
}

static int dps310_startup(dps310_data*data){
	uint8_t status;
	int r;
	if((r=dps310_write_reg(data,DPS310_PRS_CFG,0))!=0)return r;
	if((r=dps310_write_reg(data,DPS310_TMP_CFG,DPS310_TMP_EXT))!=0)return r;
	if((r=dps310_write_reg(data,DPS310_CFG_REG,0))!=0)return r;
	if((r=dps310_write_reg(data,DPS310_MEAS_CFG,0))!=0)return r;
	if((r=dps310_write_reg(data,DPS310_MEAS_CFG,DPS310_PRS_EN|DPS310_TEMP_EN|DPS310_BACKGROUND))!=0)return r;
	if((r=dps310_wait_ready(data,DPS310_COEF_RDY,DPS310_COEF_TIMEOUT_MS))!=0)return r;
	if((r=dps310_read_reg(data,DPS310_MEAS_CFG,&status))!=0)return r;
	(void)status;
	if((r=dps310_read_coefficients(data))!=0)return r;
	if((r=dps310_read_reg(data,0x32,&status))!=0)return r;
	if(!(status&BIT(1))){
		if((r=dps310_write_reg(data,0x0e,0xa5))!=0)return r;
		if((r=dps310_write_reg(data,0x0f,0x96))!=0)return r;
		if((r=dps310_write_reg(data,0x62,0x02))!=0)return r;
		if((r=dps310_write_reg(data,0x0e,0))!=0)return r;
		if((r=dps310_write_reg(data,0x0f,0))!=0)return r;
	}
	data->pressure_scale=dps310_scale_factors[0];
	data->temp_scale=dps310_scale_factors[0];
	return 0;
}

static int dps310_read_raw(dps310_data*data,uint8_t base,uint8_t ready_bit,int32_t*value){
	uint8_t status,raw[3];
	uint32_t packed;
	int r;
	if((r=dps310_wait_ready(data,ready_bit,DPS310_READY_TIMEOUT_MS))!=0)return r;
	if((r=dps310_transfer(data,base,raw,sizeof(raw),false))!=0)return r;
	packed=((uint32_t)raw[0]<<16)|((uint32_t)raw[1]<<8)|raw[2];
	*value=dps310_sign_extend(packed,24);
	if((r=dps310_read_reg(data,DPS310_MEAS_CFG,&status))!=0)return r;
	(void)status;
	return 0;
}

static int dps310_read_temperature(dps310_data*data,int64_t*value){
	int r;
	if((r=dps310_read_raw(data,DPS310_TMP_BASE,DPS310_TMP_RDY,&data->temp_raw))!=0)return r;
	*value=((int64_t)data->temp_scale*data->c0/2+(int64_t)data->temp_raw*data->c1)*1000/data->temp_scale;
	return 0;
}

static int dps310_read_pressure(dps310_data*data,int64_t*value){
	int64_t p,t,kp,kt,pn,tn,result;
	int r;
	if((r=dps310_read_raw(data,DPS310_PRS_BASE,DPS310_PRS_RDY,&data->pressure_raw))!=0)return r;
	if((r=dps310_read_raw(data,DPS310_TMP_BASE,DPS310_TMP_RDY,&data->temp_raw))!=0)return r;
	p=data->pressure_raw,t=data->temp_raw,kp=data->pressure_scale,kt=data->temp_scale;
	pn=p/kp,tn=t/kt;
	result=data->c00;
	result+=pn*data->c10;
	result+=pn*pn*data->c20;
	result+=pn*pn*pn*data->c30;
	result+=tn*data->c01;
	result+=tn*pn*data->c11;
	result+=tn*pn*pn*data->c21;
	if(result<0)return ERANGE;
	if(result>INT64_MAX)*value=INT64_MAX;
	else *value=(int64_t)result;
	return 0;
}

static int dps310_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	dps310_data*data=hwmon?hwmon->private:NULL;
	if(unlikely(!data||!value||channel>=2U))return EINVAL;
	if(channel==0)return dps310_read_temperature(data,value);
	return dps310_read_pressure(data,value);
}

static int dps310_sensor_read(
	struct sensor_device*sensor,unsigned channel,int64_t*value
){
	dps310_data*data=sensor?sensor->private:NULL;
	int64_t result;
	int r;
	if(unlikely(!data||!value||channel>=2U))return EINVAL;
	if(channel==0){
		if((r=dps310_read_temperature(data,&result))!=0)return r;
		if(result>INT64_MAX/1000||result<INT64_MIN/1000)return ERANGE;
		*value=result*1000;
		return 0;
	}
	if((r=dps310_read_pressure(data,&result))!=0)return r;
	if(result>INT64_MAX/1000000||result<INT64_MIN/1000000)return ERANGE;
	*value=result*1000000;
	return 0;
}

static const struct sensor_ops dps310_sensor_ops={
	.read=dps310_sensor_read,
};

static const struct sensor_channel_spec dps310_sensor_channels[]={{
	.type=SENSOR_TYPE_TEMPERATURE,
	.flags=SENSOR_CH_PROCESSED,
	.scale={1,1},
	.label="temperature",
},{
	.type=SENSOR_TYPE_PRESSURE,
	.flags=SENSOR_CH_PROCESSED,
	.scale={1,1},
	.label="pressure",
}};

static const hwmon_ops dps310_hwmon_ops={
	.read=dps310_read,
};

static int dps310_probe(i2c_client*client,const i2c_device_id*id){
	dps310_data*data;
	int r;
	if(unlikely(!client||client->data||!client->adapter||!id))return EINVAL;
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))return ENOTSUP;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	data->channels[0]=(hwmon_channel_info){
		.type=HWMON_SENSOR_TEMPERATURE,
		.number=1,
		.label="temp1",
	};
	data->channels[1]=(hwmon_channel_info){
		.type=HWMON_SENSOR_PRESSURE,
		.number=1,
		.label="pressure1",
	};
	snprintf(data->name,sizeof(data->name),"dps310-%d-%02x",client->adapter->nr,client->addr);
	data->dev=(device){
		.id="dps310",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	if((r=dps310_startup(data))!=0){
		free(data);
		return r;
	}
	data->hwmon=(hwmon_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&dps310_hwmon_ops,
		.channel_info=data->channels,
		.channel_count=2,
		.private=data,
	};
	data->sensor=(struct sensor_device){
		.name=data->name,
		.dev=&data->dev,
		.ops=&dps310_sensor_ops,
		.channels=dps310_sensor_channels,
		.nchannels=ARRAY_SIZE(dps310_sensor_channels),
		.class=SENSOR_CLASS_ENVIRONMENT,
		.private=data,
	};
	client->data=data;
	if((r=sensor_device_register(&data->sensor))!=0){
		client->data=NULL;
		free(data);
		return r;
	}
	if((r=hwmon_device_register(&data->hwmon))!=0){
		sensor_device_unregister(&data->sensor);
		client->data=NULL;
		free(data);
		return r;
	}
	dev_info(&data->dev,"DPS310 pressure and temperature sensor at 0x%02x",client->addr);
	return 0;
}

static int dps310_remove(i2c_client*client){
	dps310_data*data=client?client->data:NULL;
	int reset_r,r;
	if(!data)return 0;
	reset_r=dps310_write_reg(data,DPS310_RESET,DPS310_RESET_MAGIC);
	if((r=hwmon_device_unregister(&data->hwmon))!=0)return r;
	sensor_device_unregister(&data->sensor);
	client->data=NULL;
	free(data);
	return reset_r;
}

static const i2c_device_id dps310_ids[]={
	{"dps310",0},
	{{0},0},
};

static i2c_driver dps310_driver={
	.name="dps310",
	.id_table=dps310_ids,
	.probe=dps310_probe,
	.remove=dps310_remove,
};

static void dps310_init(void){
	int r=i2c_register_driver(&dps310_driver);
	if(r&&r!=EEXIST)log_warn("DPS310 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(dps310_init);

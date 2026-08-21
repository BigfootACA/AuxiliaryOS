/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ST LSM303DLH/DLHC/DLM magnetometer, based on Linux st_magn. */

#define TAG "st-magn"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/connections/i2c.h>
#include<kernel/sensors/iio.h>

#define ST_MAGN_REG_CRA 0x00U
#define ST_MAGN_REG_CRB 0x01U
#define ST_MAGN_REG_MR 0x02U
#define ST_MAGN_REG_OUT_X_H 0x03U
#define ST_MAGN_REG_OUT_Y_H 0x07U
#define ST_MAGN_REG_OUT_Z_H 0x05U
#define ST_MAGN_REG_WHOAMI 0x0fU
#define ST_MAGN_WHOAMI 0x3cU

typedef struct st_magn{
	i2c_client*client;
	device dev;
	mutex transfer_lock;
	iio_device iio;
}st_magn;

static const iio_channel st_magn_channels[]={
	{
		.type=IIO_CHAN_MAGN,.modifier=IIO_MOD_X,.channel=0,
		.address=ST_MAGN_REG_OUT_X_H,.signed_data=true,.big_endian=true,
	},
	{
		.type=IIO_CHAN_MAGN,.modifier=IIO_MOD_Y,.channel=1,
		.address=ST_MAGN_REG_OUT_Y_H,.signed_data=true,.big_endian=true,
	},
	{
		.type=IIO_CHAN_MAGN,.modifier=IIO_MOD_Z,.channel=2,
		.address=ST_MAGN_REG_OUT_Z_H,.signed_data=true,.big_endian=true,
	},
};

static int st_magn_transfer(
	st_magn*sensor,uint8_t reg,void*read_buffer,size_t read_length,
	const void*write_buffer,size_t write_length
){
	i2c_msg messages[2];
	uint8_t command[1+sizeof(uint8_t)];
	int done=0,r;
	if(unlikely(!sensor||!sensor->client||(!read_buffer&&read_length)||
		(!write_buffer&&write_length)||write_length>sizeof(command)-1U))RET(EINVAL);
	command[0]=reg;
	if(write_length){
		memcpy(command+1,write_buffer,write_length);
		messages[0]=(i2c_msg){
			.addr=sensor->client->addr,
			.flags=sensor->client->flags&I2C_M_TEN,
			.len=(uint16_t)(write_length+1U),
			.buf=command,
		};
		r=i2c_transfer(sensor->client->adapter,messages,1,&done);
		if(r)return r;
		return done==1?0:EIO;
	}
	messages[0]=(i2c_msg){
		.addr=sensor->client->addr,
		.flags=sensor->client->flags&I2C_M_TEN,
		.len=1,
		.buf=command,
	};
	messages[1]=(i2c_msg){
		.addr=sensor->client->addr,
		.flags=(sensor->client->flags&I2C_M_TEN)|I2C_M_RD,
		.len=(uint16_t)read_length,
		.buf=read_buffer,
	};
	r=i2c_transfer(sensor->client->adapter,messages,2,&done);
	if(r)return r;
	return done==2?0:EIO;
}

static int st_magn_write_reg(st_magn*sensor,uint8_t reg,uint8_t value){
	return st_magn_transfer(sensor,reg,NULL,0,&value,1);
}

static int st_magn_read_reg(st_magn*sensor,uint8_t reg,uint8_t*value){
	if(unlikely(!value))RET(EINVAL);
	return st_magn_transfer(sensor,reg,value,1,NULL,0);
}

static int st_magn_read_sample(
	st_magn*sensor,const iio_channel*channel,int*value
){
	uint8_t bytes[2];
	int r;
	if(unlikely(!sensor||!channel||!value))RET(EINVAL);
	r=st_magn_transfer(sensor,(uint8_t)channel->address,bytes,sizeof(bytes),NULL,0);
	if(r)return r;
	*value=(int16_t)(((uint16_t)bytes[0]<<8)|bytes[1]);
	return 0;
}

static int st_magn_read_raw(
	iio_device*device,const iio_channel*channel,
	int*value,int*value2,long mask
){
	st_magn*sensor=device?device->private:NULL;
	int r;
	if(unlikely(!sensor||!channel||!value))RET(EINVAL);
	if(mask==IIO_CHAN_INFO_SCALE){
		if(value2)*value2=1100;
		*value=0;
		return IIO_VAL_INT_PLUS_MICRO;
	}
	if(mask!=IIO_CHAN_INFO_RAW)RET(EINVAL);
	if((r=mutex_lock(&sensor->transfer_lock))!=0)return r;
	r=st_magn_write_reg(sensor,ST_MAGN_REG_MR,0x00U);
	if(!r)r=st_magn_read_sample(sensor,channel,value);
	mutex_unlock(&sensor->transfer_lock);
	return r;
}

static int st_magn_write_raw(
	iio_device*device,const iio_channel*channel,
	int value,int value2,long mask
){
	st_magn*sensor=device?device->private:NULL;
	uint8_t odr;
	(void)channel;
	(void)value2;
	if(unlikely(!sensor))RET(EINVAL);
	if(mask!=IIO_CHAN_INFO_SAMP_FREQ||value<1||value>220)RET(EINVAL);
	if(value<=1)odr=0x00U;
	else if(value<=2)odr=0x04U;
	else if(value<=3)odr=0x08U;
	else if(value<=8)odr=0x0cU;
	else if(value<=15)odr=0x10U;
	else if(value<=30)odr=0x14U;
	else if(value<=75)odr=0x18U;
	else odr=0x1cU;
	return st_magn_write_reg(sensor,ST_MAGN_REG_CRA,odr);
}

static const iio_info st_magn_info={
	.read_raw=st_magn_read_raw,
	.write_raw=st_magn_write_raw,
};

static int st_magn_probe(i2c_client*client,const i2c_device_id*id){
	st_magn*sensor;
	uint8_t whoami;
	int r;
	(void)id;
	if(unlikely(!client||!client->adapter))RET(EINVAL);
	if(unlikely(!(sensor=zalloc(sizeof(*sensor)))))RET(ENOMEM);
	sensor->client=client;
	sensor->dev=(device){
		.id="st-magn",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	mutex_init(&sensor->transfer_lock,"st-magn-transfer");
	if((r=st_magn_read_reg(sensor,ST_MAGN_REG_WHOAMI,&whoami))!=0)goto fail;
	if(whoami!=ST_MAGN_WHOAMI){
		r=ENODEV;
		goto fail;
	}
	if((r=st_magn_write_reg(sensor,ST_MAGN_REG_CRA,0x14U))!=0)goto fail;
	if((r=st_magn_write_reg(sensor,ST_MAGN_REG_CRB,0x20U))!=0)goto fail;
	if((r=st_magn_write_reg(sensor,ST_MAGN_REG_MR,0x00U))!=0)goto fail;
	sensor->iio=(iio_device){
		.name=client->name,
		.dev=&sensor->dev,
		.info=&st_magn_info,
		.channels=st_magn_channels,
		.num_channels=ARRAY_SIZE(st_magn_channels),
		.private=sensor,
	};
	if((r=iio_device_register(&sensor->iio))!=0)goto fail;
	client->data=sensor;
	dev_info(&sensor->dev,"ST magnetometer registered as iio:device%u",sensor->iio.index);
	return 0;
fail:
	free(sensor);
	return r;
}

static int st_magn_remove(i2c_client*client){
	st_magn*sensor=client?client->data:NULL;
	int r;
	if(!sensor)return 0;
	if((r=iio_device_unregister(&sensor->iio))!=0)return r;
	(void)st_magn_write_reg(sensor,ST_MAGN_REG_MR,0x03U);
	client->data=NULL;
	free(sensor);
	return 0;
}

static const of_match st_magn_of_matches[]={
	{"st,lsm303dlh-magn",NULL},
	{"st,lsm303dlhc-magn",NULL},
	{"st,lsm303dlm-magn",NULL},
	{NULL,NULL},
};

static const i2c_device_id st_magn_ids[]={
	{.name="lsm303dlh_magn"},
	{.name="lsm303dlhc_magn"},
	{.name="lsm303dlm_magn"},
	{.name="st,lsm303dlh-magn"},
	{.name="st,lsm303dlhc-magn"},
	{.name="st,lsm303dlm-magn"},
	{.name=""},
};

static i2c_driver st_magn_driver={
	.name="st-magn-i2c",
	.id_table=st_magn_ids,
	.of_match_table=st_magn_of_matches,
	.probe=st_magn_probe,
	.remove=st_magn_remove,
};

static void st_magn_init(void){
	int r=i2c_register_driver(&st_magn_driver);
	if(r&&r!=EEXIST)log_warn("failed to register ST magnetometer: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(st_magn_init);

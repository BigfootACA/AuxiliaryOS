/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Fairchild FAN53526/FAN53555 and compatible single-output regulators.
 * The register layout and supported variants follow Linux fan53555.c.
 */

#define TAG "fan53555"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/power/regulator.h>

#define FAN53555_VSEL0       0x00
#define FAN53555_VSEL1       0x01
#define FAN53555_CONTROL     0x02
#define FAN53555_ID1         0x03
#define FAN53555_ID2         0x04
#define RK8602_VSEL0         0x06
#define RK8602_VSEL1         0x07
#define TCS4525_VSEL0        0x11
#define TCS4525_VSEL1        0x10
#define TCS4525_COMMAND      0x14

#define VSEL_BUCK_EN         BIT(7)
#define VSEL_MODE            BIT(6)
#define CTL_MODE_VSEL0_MODE  BIT(0)
#define CTL_MODE_VSEL1_MODE  BIT(1)
#define TCS_VSEL0_MODE       BIT(7)
#define TCS_VSEL1_MODE       BIT(6)

enum fan53555_vendor{
	FAN53526_FAIRCHILD,
	FAN53555_FAIRCHILD,
	FAN53555_ROCKCHIP,
	RK8602_ROCKCHIP,
	FAN53555_SILERGY,
	FAN53526_TCS,
};

typedef struct fan53555_data{
	i2c_client*client;
	regulator_desc desc;
	regulator_dev*rdev;
	enum fan53555_vendor vendor;
	uint8_t vol_reg;
	uint8_t en_reg;
	uint8_t mode_reg;
	uint8_t mode_mask;
	uint8_t selector_mask;
	unsigned chip_id;
	unsigned chip_rev;
}fan53555_data;

static int fan_read(fan53555_data*data,uint8_t reg,uint8_t*value){
	return i2c_smbus_read_byte_data(data->client,reg,value);
}

static int fan_write(fan53555_data*data,uint8_t reg,uint8_t value){
	return i2c_smbus_write_byte_data(data->client,reg,value);
}

static int fan_update_bits(fan53555_data*data,uint8_t reg,uint8_t mask,uint8_t value){
	uint8_t old;
	int r;
	if((r=fan_read(data,reg,&old))!=0)return r;
	value=(old&~mask)|(value&mask);
	if(value!=old)return fan_write(data,reg,value);
	return 0;
}

static int fan_enable(regulator_dev*rdev){
	fan53555_data*data=regulator_get_drvdata(rdev);
	if(data)return fan_update_bits(data,data->en_reg,VSEL_BUCK_EN,VSEL_BUCK_EN);
	return EINVAL;
}

static int fan_disable(regulator_dev*rdev){
	fan53555_data*data=regulator_get_drvdata(rdev);
	if(data)return fan_update_bits(data,data->en_reg,VSEL_BUCK_EN,0);
	return EINVAL;
}

static int fan_is_enabled(regulator_dev*rdev){
	fan53555_data*data=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	if(!data)return -EINVAL;
	if((r=fan_read(data,data->en_reg,&value))!=0)return -r;
	return !!(value&VSEL_BUCK_EN);
}

static int fan_get_voltage_sel(regulator_dev*rdev){
	fan53555_data*data=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	if(!data)return -EINVAL;
	if((r=fan_read(data,data->vol_reg,&value))!=0)return -r;
	return value&data->selector_mask;
}

static int fan_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	fan53555_data*data=regulator_get_drvdata(rdev);
	if(!data||selector>=data->desc.n_voltages)return EINVAL;
	return fan_update_bits(data,data->vol_reg,data->selector_mask,(uint8_t)selector);
}

static int fan_set_mode(regulator_dev*rdev,unsigned mode){
	fan53555_data*data=regulator_get_drvdata(rdev);
	if(!data)return EINVAL;
	switch(mode){
		case REGULATOR_MODE_FAST:
			return fan_update_bits(data,data->mode_reg,data->mode_mask,data->mode_mask);
		case REGULATOR_MODE_NORMAL:
			return fan_update_bits(data,data->mode_reg,data->mode_mask,0);
		default:return EINVAL;
	}
}

static unsigned fan_get_mode(regulator_dev*rdev){
	fan53555_data*data=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	if(!data)return REGULATOR_MODE_INVALID;
	if((r=fan_read(data,data->mode_reg,&value))!=0){
		errno=r;
		return REGULATOR_MODE_INVALID;
	}
	return value&data->mode_mask?REGULATOR_MODE_FAST:REGULATOR_MODE_NORMAL;
}

static const regulator_ops fan_ops={
	.enable=fan_enable,
	.disable=fan_disable,
	.is_enabled=fan_is_enabled,
	.get_voltage_sel=fan_get_voltage_sel,
	.set_voltage_sel=fan_set_voltage_sel,
	.set_mode=fan_set_mode,
	.get_mode=fan_get_mode,
};

static int fan_setup(fan53555_data*data,unsigned sleep_vsel){
	unsigned count,min,step;
	if(sleep_vsel>1)return EINVAL;
	switch(data->vendor){
		case FAN53526_FAIRCHILD:
			if(data->chip_id!=1||data->chip_rev!=8)return ENODEV;
			min=600000,step=6250,count=128;
			break;
		case FAN53555_FAIRCHILD:
			switch(data->chip_id){
				case 0:
					if(data->chip_rev==3)min=600000,step=10000;
					else if(data->chip_rev==15)min=800000,step=10000;
					else return ENODEV;
					break;
				case 1:case 3:case 5:case 8:min=600000,step=10000;break;
				case 4:min=603000,step=12826;break;
				default:return ENODEV;
			}
			count=64;
			break;
		case FAN53555_ROCKCHIP:
			if(data->chip_id!=8)return ENODEV;
			min=712500,step=12500,count=64;
			break;
		case RK8602_ROCKCHIP:
			if(data->chip_id!=10)return ENODEV;
			min=500000,step=6250,count=160;
			break;
		case FAN53555_SILERGY:
			if(data->chip_id!=8&&data->chip_id!=9)return ENODEV;
			min=712500,step=12500,count=64;
			break;
		case FAN53526_TCS:
			if(data->chip_id!=12&&data->chip_id!=0)return ENODEV;
			min=600000,step=6250,count=128;
			break;
		default:return EINVAL;
	}
	data->desc.min_uV=min,data->desc.uV_step=step;
	data->desc.n_voltages=count;
	data->selector_mask=count>128?0xff:(uint8_t)(count-1);
	switch(data->vendor){
		case RK8602_ROCKCHIP:
			data->vol_reg=sleep_vsel?RK8602_VSEL0:RK8602_VSEL1;
			data->en_reg=sleep_vsel?FAN53555_VSEL0:FAN53555_VSEL1;
			data->mode_reg=data->en_reg,data->mode_mask=VSEL_MODE;
			break;
		case FAN53526_TCS:
			data->vol_reg=sleep_vsel?TCS4525_VSEL0:TCS4525_VSEL1;
			data->en_reg=data->vol_reg,data->mode_reg=TCS4525_COMMAND;
			data->mode_mask=sleep_vsel?TCS_VSEL0_MODE:TCS_VSEL1_MODE;
			break;
		default:
			data->vol_reg=sleep_vsel?FAN53555_VSEL0:FAN53555_VSEL1;
			data->en_reg=data->vol_reg;
			if(data->vendor==FAN53526_FAIRCHILD){
				data->mode_reg=FAN53555_CONTROL;
				data->mode_mask=sleep_vsel?CTL_MODE_VSEL0_MODE:
					CTL_MODE_VSEL1_MODE;
			}else data->mode_reg=data->vol_reg,data->mode_mask=VSEL_MODE;
	}
	return 0;
}

static int fan_probe(i2c_client*client,const i2c_device_id*id){
	fan53555_data*data;
	regulator_config config;
	uint32_t sleep_vsel=0;
	uint8_t value;
	int r;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))
		return EINVAL;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	data->vendor=client->of_match?
		(enum fan53555_vendor)(uintptr_t)client->of_match->data:
		(enum fan53555_vendor)(id?id->driver_data:(uintptr_t)-1);
	if((r=fan_read(data,FAN53555_ID1,&value))!=0)goto fail;
	data->chip_id=value&0xf;
	if((r=fan_read(data,FAN53555_ID2,&value))!=0)goto fail;
	data->chip_rev=value&0xf;
	// optional, VSEL0 when absent; a missing property is -FDT_ERR_NOTFOUND, not ENOENT
	r=of_read_u32(&client->of_node,"fcs,suspend-voltage-selector",&sleep_vsel);
	if(r==-FDT_ERR_NOTFOUND)sleep_vsel=0;
	else if(r){
		r=EINVAL;
		goto fail;
	}
	if((r=fan_setup(data,sleep_vsel))!=0)goto fail;
	data->desc.name="fan53555-reg";
	data->desc.supply_name="vin";
	data->desc.ops=&fan_ops;
	memzero(&config,sizeof(config));
	config.dev=client->adapter->dev;
	config.of_node=&client->of_node;
	config.supply_of_node=&client->of_node;
	config.driver_data=data;
	if(unlikely(!(data->rdev=regulator_register(&data->desc,&config)))){
		r=errno?:EIO;
		goto fail;
	}
	client->data=data;
	log_info("%s option %u revision %u at 0x%02x",client->name,data->chip_id,data->chip_rev,client->addr);
	return 0;
	fail:
	free(data);
	return r;
}

static int fan_remove(i2c_client*client){
	fan53555_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if(data->rdev&&(r=regulator_unregister(data->rdev))!=0)return r;
	data->rdev=NULL,data->client=NULL;
	client->data=NULL;
	free(data);
	return 0;
}

static const of_match fan_of_match[]={
	{"fcs,fan53526",(void*)(uintptr_t)FAN53526_FAIRCHILD},
	{"fcs,fan53555",(void*)(uintptr_t)FAN53555_FAIRCHILD},
	{"rockchip,rk8600",(void*)(uintptr_t)FAN53555_ROCKCHIP},
	{"rockchip,rk8601",(void*)(uintptr_t)FAN53555_ROCKCHIP},
	{"rockchip,rk8602",(void*)(uintptr_t)RK8602_ROCKCHIP},
	{"rockchip,rk8603",(void*)(uintptr_t)RK8602_ROCKCHIP},
	{"silergy,syr827",(void*)(uintptr_t)FAN53555_SILERGY},
	{"silergy,syr828",(void*)(uintptr_t)FAN53555_SILERGY},
	{"tcs,tcs4525",(void*)(uintptr_t)FAN53526_TCS},
	{"tcs,tcs4526",(void*)(uintptr_t)FAN53526_TCS},
	{NULL,NULL},
};

static const i2c_device_id fan_ids[]={
	{"fan53526",FAN53526_FAIRCHILD},
	{"fan53555",FAN53555_FAIRCHILD},
	{"rk8600",FAN53555_ROCKCHIP},
	{"rk8601",FAN53555_ROCKCHIP},
	{"rk8602",RK8602_ROCKCHIP},
	{"rk8603",RK8602_ROCKCHIP},
	{"syr827",FAN53555_SILERGY},
	{"syr828",FAN53555_SILERGY},
	{"tcs4525",FAN53526_TCS},
	{"tcs4526",FAN53526_TCS},
	{{0},0},
};

static i2c_driver fan_driver={
	.name="fan53555-regulator",
	.id_table=fan_ids,
	.of_match_table=fan_of_match,
	.probe=fan_probe,
	.remove=fan_remove,
};

static void fan_init(void){
	int r=i2c_register_driver(&fan_driver);
	if(r&&r!=EEXIST)log_warn("driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(fan_init);

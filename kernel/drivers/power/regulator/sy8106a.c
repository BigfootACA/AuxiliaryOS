/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Silergy SY8106A regulator support, adapted from Linux
 * drivers/regulator/sy8106a-regulator.c.
 */

#define TAG "sy8106a"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/core/log.h>
#include<kernel/power/regulator.h>

#define SY8106A_REG_VOUT1_SEL       0x01U
#define SY8106A_VOUT1_SEL_MASK      0x7fU
#define SY8106A_GO_BIT              BIT(7)

#define SY8106A_MIN_UV              680000U
#define SY8106A_MAX_UV              1950000U
#define SY8106A_STEP_UV             10000U
#define SY8106A_VOLTAGE_COUNT \
	(((SY8106A_MAX_UV-SY8106A_MIN_UV)/SY8106A_STEP_UV)+1U)

typedef struct sy8106a_data{
	i2c_client*client;
	regulator_desc desc;
	regulator_dev*rdev;
}sy8106a_data;

static int sy8106a_read(sy8106a_data*data,uint8_t*value){
	if(unlikely(!data||!data->client||!value))return EINVAL;
	return i2c_smbus_read_byte_data(data->client,SY8106A_REG_VOUT1_SEL,value);
}

static int sy8106a_write(sy8106a_data*data,uint8_t value){
	if(unlikely(!data||!data->client))return EINVAL;
	return i2c_smbus_write_byte_data(data->client,SY8106A_REG_VOUT1_SEL,value);
}

static int sy8106a_get_voltage_sel(regulator_dev*rdev){
	sy8106a_data*data=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	if(unlikely(!data))return -EINVAL;
	if((r=sy8106a_read(data,&value))!=0)return -r;
	return value&SY8106A_VOUT1_SEL_MASK;
}

static int sy8106a_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	sy8106a_data*data=regulator_get_drvdata(rdev);
	uint8_t value,new_value;
	int r;
	if(unlikely(!data||selector>=SY8106A_VOLTAGE_COUNT))return EINVAL;
	if((r=sy8106a_read(data,&value))!=0)return r;
	new_value=(value&~SY8106A_VOUT1_SEL_MASK)|
		((uint8_t)selector&SY8106A_VOUT1_SEL_MASK);
	if(new_value!=value)return sy8106a_write(data,new_value);
	return 0;
}

static const regulator_ops sy8106a_ops={
	.get_voltage_sel=sy8106a_get_voltage_sel,
	.set_voltage_sel=sy8106a_set_voltage_sel,
};

static int sy8106a_probe(i2c_client*client,const i2c_device_id*id){
	sy8106a_data*data;
	regulator_config config;
	uint32_t fixed_uV,selector;
	uint8_t value;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))
		return EINVAL;
	if((r=of_read_u32(&client->of_node,"silergy,fixed-microvolt",&fixed_uV))!=0)return r;
	if(fixed_uV<SY8106A_MIN_UV||fixed_uV>SY8106A_MAX_UV)return EINVAL;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	if((r=sy8106a_read(data,&value))!=0)goto fail;
	/* Without GO, the selector pins override I2C.  Preserve Linux's
	 * behaviour by seeding the selector from the board's fixed voltage. */
	if(!(value&SY8106A_GO_BIT)){
		selector=(fixed_uV-SY8106A_MIN_UV)/SY8106A_STEP_UV;
		if((r=sy8106a_write(data,(uint8_t)selector|SY8106A_GO_BIT))!=0)goto fail;
	}
	data->desc=(regulator_desc){
		.name="SY8106A",
		.ops=&sy8106a_ops,
		.n_voltages=SY8106A_VOLTAGE_COUNT,
		.min_uV=SY8106A_MIN_UV,
		.uV_step=SY8106A_STEP_UV,
	};
	config=(regulator_config){
		.dev=client->adapter->dev,
		.of_node=&client->of_node,
		.supply_of_node=&client->of_node,
		.driver_data=data,
	};
	if(unlikely(!(data->rdev=regulator_register(&data->desc,&config)))){
		r=errno?:EIO;
		goto fail;
	}
	client->data=data;
	log_info("SY8106A regulator at 0x%02x",client->addr);
	return 0;
	fail:
	free(data);
	return r;
}

static int sy8106a_remove(i2c_client*client){
	sy8106a_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if(data->rdev&&(r=regulator_unregister(data->rdev))!=0)return r;
	client->data=NULL;
	data->client=NULL,data->rdev=NULL;
	free(data);
	return 0;
}

static const of_match sy8106a_of_match[]={
	{"silergy,sy8106a",NULL},
	{NULL,NULL},
};

static const i2c_device_id sy8106a_ids[]={
	{"sy8106a",0},
	{{0},0},
};

static i2c_driver sy8106a_driver={
	.name="sy8106a",
	.id_table=sy8106a_ids,
	.of_match_table=sy8106a_of_match,
	.probe=sy8106a_probe,
	.remove=sy8106a_remove,
};

static void sy8106a_init(void){
	int r=i2c_register_driver(&sy8106a_driver);
	if(r&&r!=EEXIST)log_warn("driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(sy8106a_init);

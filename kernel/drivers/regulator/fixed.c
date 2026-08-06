/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Fixed voltage regulator provider
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/regulator.h>

struct fixed_regulator_data{
	regulator_desc desc;
	regulator_dev*rdev;
	char*name;
	char*supply_name;
	bool enabled;
};

static int fixed_enable(regulator_dev*rdev){
	struct fixed_regulator_data*data=regulator_get_drvdata(rdev);
	if(unlikely(!data))return EINVAL;
	data->enabled=true;
	return 0;
}

static int fixed_disable(regulator_dev*rdev){
	struct fixed_regulator_data*data=regulator_get_drvdata(rdev);
	if(unlikely(!data))return EINVAL;
	data->enabled=false;
	return 0;
}

static int fixed_is_enabled(regulator_dev*rdev){
	struct fixed_regulator_data*data=regulator_get_drvdata(rdev);
	return data?(data->enabled?1:0):EINVAL;
}

static int fixed_list_voltage(regulator_dev*rdev,unsigned selector){
	const regulator_desc*desc=regulator_get_desc(rdev);
	if(unlikely(!desc||selector))return EINVAL;
	return desc->fixed_uV>INT_MAX?ERANGE:(int)desc->fixed_uV;
}

static const regulator_ops fixed_ops={
	.enable=fixed_enable,
	.disable=fixed_disable,
	.is_enabled=fixed_is_enabled,
	.list_voltage=fixed_list_voltage,
};

static int fixed_probe(device*dev){
	struct fixed_regulator_data*data;
	regulator_config config;
	uint32_t min=0,max=0;
	int min_ret,max_ret;
	if(unlikely(!dev||!(data=dev->data)))return EINVAL;
	data->name=of_read_string(&dev->of,"regulator-name",NULL);
	if(!data->name)data->name=strdup(dev->id);
	if(unlikely(!data->name))return ENOMEM;
	min_ret=of_read_u32(&dev->of,"regulator-min-microvolt",&min);
	max_ret=of_read_u32(&dev->of,"regulator-max-microvolt",&max);
	if(min_ret<0&&max_ret>=0)min=max;
	else if(min_ret>=0&&max_ret<0)max=min;
	if(min!=max)return EINVAL;
	data->supply_name=of_read_string(&dev->of,"regulator-supply-name",NULL);
	if(!data->supply_name&&of_count_u32(&dev->of,"vin-supply")>=0)
		data->supply_name=strdup("vin");
	data->desc=(regulator_desc){
		.name=data->name,
		.supply_name=data->supply_name,
		.ops=&fixed_ops,
		.n_voltages=min_ret<0&&max_ret<0?0:1,
		.fixed_uV=min,
	};
	memzero(&config,sizeof(config));
	config.dev=dev,config.driver_data=data;
	if(unlikely(!(data->rdev=regulator_register(&data->desc,&config))))return errno?:EIO;
	return 0;
}

static of_match fixed_regulator_of_match[]={
	{"regulator-fixed",NULL},
	{NULL,NULL},
};

static driver fixed_regulator_driver={
	.id="regulator-fixed",
	.name="Fixed Voltage Regulator",
	.type=DRIVER_REG,
	.data_size=sizeof(struct fixed_regulator_data),
	.probe=fixed_probe,
	.of=fixed_regulator_of_match,
};

REGISTER_DRIVER(fixed_regulator_driver);

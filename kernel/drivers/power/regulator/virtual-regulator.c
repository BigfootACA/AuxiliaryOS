/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Adjustable virtual regulator provider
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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>

struct virtual_regulator_data{
	regulator_desc desc;
	regulator_dev*rdev;
	char*name;
	char*supply_name;
	unsigned selector;
	bool enabled;
};

static int virtual_enable(regulator_dev*rdev){
	struct virtual_regulator_data*data=regulator_get_drvdata(rdev);
	if(unlikely(!data))return EINVAL;
	data->enabled=true;
	return 0;
}

static int virtual_disable(regulator_dev*rdev){
	struct virtual_regulator_data*data=regulator_get_drvdata(rdev);
	if(unlikely(!data))return EINVAL;
	data->enabled=false;
	return 0;
}

static int virtual_is_enabled(regulator_dev*rdev){
	struct virtual_regulator_data*data=regulator_get_drvdata(rdev);
	return data?(data->enabled?1:0):-EINVAL;
}

static int virtual_get_sel(regulator_dev*rdev){
	struct virtual_regulator_data*data=regulator_get_drvdata(rdev);
	return data?(int)data->selector:-EINVAL;
}

static int virtual_set_sel(regulator_dev*rdev,unsigned selector){
	struct virtual_regulator_data*data=regulator_get_drvdata(rdev);
	if(unlikely(!data||selector>=data->desc.n_voltages))return EINVAL;
	data->selector=selector;
	return 0;
}

static const regulator_ops virtual_ops={
	.enable=virtual_enable,
	.disable=virtual_disable,
	.is_enabled=virtual_is_enabled,
	.get_voltage_sel=virtual_get_sel,
	.set_voltage_sel=virtual_set_sel,
};

static void virtual_release(struct virtual_regulator_data*data){
	if(!data)return;
	free(data->supply_name);
	data->supply_name=NULL;
	free(data->name);
	data->name=NULL;
}

static int virtual_probe(device*dev){
	struct virtual_regulator_data*data;
	regulator_config config;
	uint32_t min,max,step,initial=0;
	uint64_t count;
	int r;
	if(unlikely(!dev||!(data=dev->data)))return EINVAL;
	data->name=of_read_string(&dev->of,"regulator-name",NULL);
	if(!data->name)data->name=strdup(dev->id);
	if(unlikely(!data->name))return ENOMEM;
	if(
		of_read_u32(&dev->of,"regulator-min-microvolt",&min)<0||
		of_read_u32(&dev->of,"regulator-max-microvolt",&max)<0||of_read_u32(&dev->of,"regulator-microvolt-step",&step)<0
	){
		r=EINVAL;
		goto fail;
	}
	if(!step||max<min||(max-min)%step){
		r=EINVAL;
		goto fail;
	}
	count=(uint64_t)(max-min)/step+1;
	if(count>UINT_MAX){
		r=ERANGE;
		goto fail;
	}
	of_read_u32(&dev->of,"regulator-initial-selector",&initial);
	if(initial>=count){
		r=EINVAL;
		goto fail;
	}
	data->supply_name=of_read_string(&dev->of,"regulator-supply-name",NULL);
	if(!data->supply_name&&of_count_u32(&dev->of,"vin-supply")>=0){
		data->supply_name=strdup("vin");
		if(!data->supply_name){
			r=ENOMEM;
			goto fail;
		}
	}
	data->selector=initial;
	data->desc=(regulator_desc){
		.name=data->name,
		.supply_name=data->supply_name,
		.ops=&virtual_ops,
		.n_voltages=(unsigned)count,
		.min_uV=min,
		.uV_step=step,
	};
	memzero(&config,sizeof(config));
	config.dev=dev;
	config.driver_data=data;
	if(unlikely(!(data->rdev=regulator_register(&data->desc,&config)))){
		r=errno?:EIO;
		goto fail;
	}
	return 0;
	fail:
	virtual_release(data);
	return r;
}

static int virtual_remove(device*dev){
	struct virtual_regulator_data*data=dev?dev->data:NULL;
	int r;
	if(!data)return 0;
	if(data->rdev&&(r=regulator_unregister(data->rdev))!=0)return r;
	data->rdev=NULL;
	virtual_release(data);
	return 0;
}

static of_match virtual_regulator_of_match[]={
	{"bigfoot,virtual-regulator",NULL},
	{"regulator-virtual",NULL},
	{NULL,NULL},
};

static driver virtual_regulator_driver={
	.id="regulator-virtual",
	.name="Adjustable Virtual Regulator",
	.type=DRIVER_REG,
	.data_size=sizeof(struct virtual_regulator_data),
	.probe=virtual_probe,
	.remove=virtual_remove,
	.of=virtual_regulator_of_match,
};

REGISTER_DRIVER(virtual_regulator_driver);

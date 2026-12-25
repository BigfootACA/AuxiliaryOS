/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-stub-regulator"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>

typedef struct qcom_stub_regulator{
	regulator_desc desc;
	regulator_dev*rdev;
	char*name;
	uint32_t min_uV;
	uint32_t max_uV;
	uint32_t hpm_min_load_uA;
	uint32_t system_load_uA;
	unsigned selector;
	unsigned mode;
	bool enabled;
}qcom_stub_regulator;

static int qcom_stub_enable(regulator_dev*rdev){
	qcom_stub_regulator*stub=regulator_get_drvdata(rdev);
	if(unlikely(!stub))return EINVAL;
	stub->enabled=true;
	return 0;
}

static int qcom_stub_disable(regulator_dev*rdev){
	qcom_stub_regulator*stub=regulator_get_drvdata(rdev);
	if(unlikely(!stub))return EINVAL;
	stub->enabled=false;
	return 0;
}

static int qcom_stub_is_enabled(regulator_dev*rdev){
	qcom_stub_regulator*stub=regulator_get_drvdata(rdev);
	return stub?(stub->enabled?1:0):-EINVAL;
}

static int qcom_stub_list_voltage(regulator_dev*rdev,unsigned selector){
	qcom_stub_regulator*stub=regulator_get_drvdata(rdev);
	if(unlikely(!stub||selector>=stub->desc.n_voltages))return -EINVAL;
	return (int)(selector?stub->max_uV:stub->min_uV);
}

static int qcom_stub_get_voltage_sel(regulator_dev*rdev){
	qcom_stub_regulator*stub=regulator_get_drvdata(rdev);
	return stub?(int)stub->selector:-EINVAL;
}

static int qcom_stub_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	qcom_stub_regulator*stub=regulator_get_drvdata(rdev);
	if(unlikely(!stub||selector>=stub->desc.n_voltages))return EINVAL;
	stub->selector=selector;
	return 0;
}

static int qcom_stub_set_mode(regulator_dev*rdev,unsigned mode){
	qcom_stub_regulator*stub=regulator_get_drvdata(rdev);
	if(unlikely(!stub||(mode!=REGULATOR_MODE_NORMAL&&mode!=REGULATOR_MODE_IDLE)))return EINVAL;
	stub->mode=mode;
	return 0;
}

static unsigned qcom_stub_get_mode(regulator_dev*rdev){
	qcom_stub_regulator*stub=regulator_get_drvdata(rdev);
	return stub?stub->mode:REGULATOR_MODE_INVALID;
}

static unsigned qcom_stub_get_optimum_mode(regulator_dev*rdev,int input_uV,int output_uV,int load_uA){
	qcom_stub_regulator*stub=regulator_get_drvdata(rdev);
	uint64_t total;
	(void)input_uV,(void)output_uV;
	if(!stub||load_uA<0)return REGULATOR_MODE_INVALID;
	total=(uint64_t)(unsigned)load_uA+stub->system_load_uA;
	return total>=stub->hpm_min_load_uA?REGULATOR_MODE_NORMAL:REGULATOR_MODE_IDLE;
}

static const regulator_ops qcom_stub_ops={
	.enable=qcom_stub_enable,
	.disable=qcom_stub_disable,
	.is_enabled=qcom_stub_is_enabled,
	.list_voltage=qcom_stub_list_voltage,
	.get_voltage_sel=qcom_stub_get_voltage_sel,
	.set_voltage_sel=qcom_stub_set_voltage_sel,
	.set_mode=qcom_stub_set_mode,
	.get_mode=qcom_stub_get_mode,
	.get_optimum_mode=qcom_stub_get_optimum_mode,
};

static void qcom_stub_release(qcom_stub_regulator*stub){
	if(!stub)return;
	free(stub->name);
	stub->name=NULL;
}

static int qcom_stub_probe(device*dev){
	qcom_stub_regulator*stub;
	regulator_config config;
	int min_ret,max_ret,r;
	if(unlikely(!dev||!(stub=dev->data)))return EINVAL;
	if(!(stub->name=of_read_string(&dev->of,"regulator-name",NULL)))return EINVAL;
	min_ret=of_read_u32(&dev->of,"regulator-min-microvolt",&stub->min_uV);
	max_ret=of_read_u32(&dev->of,"regulator-max-microvolt",&stub->max_uV);
	if(min_ret<0&&max_ret>=0)stub->min_uV=stub->max_uV;
	else if(min_ret>=0&&max_ret<0)stub->max_uV=stub->min_uV;
	if(stub->min_uV>stub->max_uV){
		r=EINVAL;
		goto fail;
	}
	(void)of_read_u32(&dev->of,"qcom,hpm-min-load",&stub->hpm_min_load_uA);
	(void)of_read_u32(&dev->of,"qcom,system-load",&stub->system_load_uA);
	stub->mode=stub->system_load_uA>=stub->hpm_min_load_uA?REGULATOR_MODE_NORMAL:REGULATOR_MODE_IDLE;
	stub->desc=(regulator_desc){
		.name=stub->name,
		.ops=&qcom_stub_ops,
		.n_voltages=min_ret<0&&max_ret<0?0U:(stub->min_uV==stub->max_uV?1U:2U),
		.fixed_uV=(min_ret>=0||max_ret>=0)&&stub->min_uV==stub->max_uV?stub->min_uV:0U,
	};
	memzero(&config,sizeof(config));
	config.dev=dev;
	config.of_node=&dev->of;
	config.driver_data=stub;
	if(!(stub->rdev=regulator_register(&stub->desc,&config))){
		r=errno?:EIO;
		goto fail;
	}
	dev_info(dev,"registered Qualcomm stub regulator %s",stub->name);
	return 0;
fail:
	qcom_stub_release(stub);
	return r;
}

static int qcom_stub_remove(device*dev){
	qcom_stub_regulator*stub=dev?dev->data:NULL;
	int r;
	if(!stub)return EINVAL;
	if(stub->rdev&&(r=regulator_unregister(stub->rdev))!=0)return r;
	stub->rdev=NULL;
	qcom_stub_release(stub);
	return 0;
}

static const of_match qcom_stub_matches[]={
	{"qcom,stub-regulator",NULL},
	{NULL,NULL},
};

static driver qcom_stub_driver={
	.id="qcom-stub-regulator",
	.name="Qualcomm stub regulator",
	.type=DRIVER_REG,
	.data_size=sizeof(qcom_stub_regulator),
	.probe=qcom_stub_probe,
	.remove=qcom_stub_remove,
	.of=(of_match*)qcom_stub_matches,
};

REGISTER_DRIVER(qcom_stub_driver);

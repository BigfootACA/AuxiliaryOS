/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm downstream GDSC regulator binding compatibility. */

#define TAG "qcom-gdsc-regulator"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>

#define GDSC_CFG_OFFSET           0x04U
#define GDSC_POWER_ON             BIT(31)
#define GDSC_POWER_UP_COMPLETE    BIT(16)
#define GDSC_POWER_DOWN_COMPLETE  BIT(15)
#define GDSC_EN_REST_WAIT_MASK    (0xfU<<20)
#define GDSC_EN_FEW_WAIT_MASK     (0xfU<<16)
#define GDSC_CLK_DIS_WAIT_MASK    (0xfU<<12)
#define GDSC_HW_CONTROL           BIT(1)
#define GDSC_SW_OVERRIDE          BIT(2)
#define GDSC_SW_COLLAPSE          BIT(0)
#define GDSC_DEFAULT_TIMEOUT_US   1500U

typedef struct qcom_gdsc_regulator{
	device*dev;
	uint8_t*base;
	regulator_desc desc;
	regulator_dev*rdev;
	regmap*collapse;
	uint32_t collapse_mask;
	unsigned timeout_us;
	uint8_t en_rest_wait;
	uint8_t en_few_wait;
	uint8_t clk_dis_wait;
	bool poll_cfg;
	bool no_status_disable;
	bool support_hw_trigger;
}qcom_gdsc_regulator;

static uint32_t qcom_gdsc_read(qcom_gdsc_regulator*gdsc,unsigned offset){
	return mmio_read32(gdsc->base+offset);
}

static void qcom_gdsc_write(qcom_gdsc_regulator*gdsc,unsigned offset,uint32_t value){
	mmio_write32(gdsc->base+offset,value);
	(void)mmio_read32(gdsc->base+offset);
}

static bool qcom_gdsc_status(qcom_gdsc_regulator*gdsc,bool enabled){
	uint32_t value;
	if(gdsc->poll_cfg){
		value=qcom_gdsc_read(gdsc,GDSC_CFG_OFFSET);
		return !!(value&(enabled?GDSC_POWER_UP_COMPLETE:GDSC_POWER_DOWN_COMPLETE));
	}
	value=qcom_gdsc_read(gdsc,0);
	return enabled?!!(value&GDSC_POWER_ON):!(value&GDSC_POWER_ON);
}

static int qcom_gdsc_wait(qcom_gdsc_regulator*gdsc,bool enabled){
	for(unsigned elapsed=0;elapsed<gdsc->timeout_us;elapsed++){
		if(qcom_gdsc_status(gdsc,enabled))return 0;
		usleep(1);
	}
	return ETIMEDOUT;
}

static int qcom_gdsc_enable(regulator_dev*rdev){
	qcom_gdsc_regulator*gdsc=regulator_get_drvdata(rdev);
	uint32_t value;
	int r;
	if(unlikely(!gdsc||!gdsc->base))return EINVAL;
	value=qcom_gdsc_read(gdsc,0);
	value&=~(
		GDSC_HW_CONTROL|GDSC_SW_OVERRIDE|
		GDSC_EN_REST_WAIT_MASK|GDSC_EN_FEW_WAIT_MASK|GDSC_CLK_DIS_WAIT_MASK
	);
	if(!gdsc->collapse)value&=~GDSC_SW_COLLAPSE;
	value|=(uint32_t)gdsc->en_rest_wait<<20;
	value|=(uint32_t)gdsc->en_few_wait<<16;
	value|=(uint32_t)gdsc->clk_dis_wait<<12;
	qcom_gdsc_write(gdsc,0,value);
	if(gdsc->collapse&&(r=regmap_clear_bits(gdsc->collapse,0,gdsc->collapse_mask)))return r;
	usleep(1);
	if((r=qcom_gdsc_wait(gdsc,true))!=0)
		dev_err(gdsc->dev,"GDSC enable timed out: GDSCR 0x%08x",qcom_gdsc_read(gdsc,0));
	return r;
}

static int qcom_gdsc_disable(regulator_dev*rdev){
	qcom_gdsc_regulator*gdsc=regulator_get_drvdata(rdev);
	uint32_t value;
	int r;
	if(unlikely(!gdsc||!gdsc->base))return EINVAL;
	if(gdsc->collapse){
		if((r=regmap_set_bits(gdsc->collapse,0,gdsc->collapse_mask)))return r;
	}else{
		value=qcom_gdsc_read(gdsc,0)|GDSC_SW_COLLAPSE;
		qcom_gdsc_write(gdsc,0,value);
	}
	usleep(1);
	if(gdsc->no_status_disable){
		usleep(gdsc->timeout_us);
		return 0;
	}
	if((r=qcom_gdsc_wait(gdsc,false))!=0)
		dev_err(gdsc->dev,"GDSC disable timed out: GDSCR 0x%08x",qcom_gdsc_read(gdsc,0));
	return r;
}

static int qcom_gdsc_is_enabled(regulator_dev*rdev){
	qcom_gdsc_regulator*gdsc=regulator_get_drvdata(rdev);
	uint32_t value;
	int r;
	if(unlikely(!gdsc||!gdsc->base))return -EINVAL;
	if(gdsc->collapse){
		if((r=regmap_read(gdsc->collapse,0,&value)))return -r;
		return !(value&gdsc->collapse_mask);
	}
	value=qcom_gdsc_read(gdsc,0);
	return !!((value&GDSC_POWER_ON)&&!(value&GDSC_SW_COLLAPSE));
}

static int qcom_gdsc_set_mode(regulator_dev*rdev,unsigned mode){
	qcom_gdsc_regulator*gdsc=regulator_get_drvdata(rdev);
	uint32_t value;
	if(unlikely(!gdsc||!gdsc->base))return EINVAL;
	if(!gdsc->support_hw_trigger)return ENOTSUP;
	value=qcom_gdsc_read(gdsc,0);
	if(mode==REGULATOR_MODE_FAST)value|=GDSC_HW_CONTROL;
	else if(mode==REGULATOR_MODE_NORMAL)value&=~GDSC_HW_CONTROL;
	else return EINVAL;
	qcom_gdsc_write(gdsc,0,value);
	usleep(1);
	return mode==REGULATOR_MODE_NORMAL?qcom_gdsc_wait(gdsc,true):0;
}

static unsigned qcom_gdsc_get_mode(regulator_dev*rdev){
	qcom_gdsc_regulator*gdsc=regulator_get_drvdata(rdev);
	if(unlikely(!gdsc||!gdsc->base))return REGULATOR_MODE_INVALID;
	return qcom_gdsc_read(gdsc,0)&GDSC_HW_CONTROL?REGULATOR_MODE_FAST:REGULATOR_MODE_NORMAL;
}

static const regulator_ops qcom_gdsc_ops={
	.enable=qcom_gdsc_enable,
	.disable=qcom_gdsc_disable,
	.is_enabled=qcom_gdsc_is_enabled,
	.set_mode=qcom_gdsc_set_mode,
	.get_mode=qcom_gdsc_get_mode,
};

static int qcom_gdsc_probe(device*dev){
	qcom_gdsc_regulator*gdsc;
	regulator_config config;
	uint32_t value;
	if(unlikely(!dev||!(gdsc=dev->data)||!dev->res||dev->res->length<sizeof(uint32_t)))return EINVAL;
	gdsc->dev=dev;
	gdsc->base=(uint8_t*)(uintptr_t)dev->res->base;
	gdsc->timeout_us=GDSC_DEFAULT_TIMEOUT_US;
	gdsc->en_rest_wait=2U;
	gdsc->en_few_wait=8U;
	gdsc->clk_dis_wait=2U;
	if(!of_read_u32(&dev->of,"qcom,gds-timeout",&value))gdsc->timeout_us=value?:GDSC_DEFAULT_TIMEOUT_US;
	if(!of_read_u32(&dev->of,"qcom,en-rest-wait-val",&value))gdsc->en_rest_wait=(uint8_t)(value&0xfU);
	if(!of_read_u32(&dev->of,"qcom,en-few-wait-val",&value))gdsc->en_few_wait=(uint8_t)(value&0xfU);
	if(!of_read_u32(&dev->of,"qcom,clk-dis-wait-val",&value))gdsc->clk_dis_wait=(uint8_t)(value&0xfU);
	gdsc->poll_cfg=of_count_u8(&dev->of,"qcom,poll-cfg-gdscr")>=0||of_count_u8(&dev->of,"qcom,support-cfg-gdscr")>=0;
	gdsc->no_status_disable=of_count_u8(&dev->of,"qcom,no-status-check-on-disable")>=0;
	gdsc->support_hw_trigger=of_count_u8(&dev->of,"qcom,support-hw-trigger")>=0;
	if(of_read_bool(&dev->of,"qcom,collapse-vote")){
		of_phandle_args args;
		int r=of_parse_phandle_with_fixed_args(&dev->of,"qcom,collapse-vote",1,0,&args);
		if(r)return r;
		if(args.args[0]>31||of_count_u32(&dev->of,"qcom,collapse-vote")!=2)return EINVAL;
		gdsc->collapse=syscon_node_to_regmap(&args.node);
		if(!gdsc->collapse)return errno?:EPROBE_DEFER;
		gdsc->collapse_mask=BIT(args.args[0]);
	}
	gdsc->desc=(regulator_desc){.name="qcom-gdsc",.ops=&qcom_gdsc_ops,
		.supply_name=of_read_bool(&dev->of,"parent-supply")?"parent":NULL};
	config=(regulator_config){.dev=dev,.of_node=&dev->of,.driver_data=gdsc};
	if(unlikely(!(gdsc->rdev=regulator_register(&gdsc->desc,&config))))return errno?:EIO;
	dev_verbose(dev,"registered downstream GDSC regulator");
	return 0;
}

static int qcom_gdsc_remove(device*dev){
	qcom_gdsc_regulator*gdsc=dev?dev->data:NULL;
	int r;
	if(unlikely(!gdsc||!gdsc->rdev))return EINVAL;
	if((r=regulator_unregister(gdsc->rdev))!=0)return r;
	gdsc->rdev=NULL;
	return 0;
}

static of_match qcom_gdsc_matches[]={
	{"qcom,gdsc",NULL},
	{NULL,NULL},
};

static driver qcom_gdsc_driver={
	.id="qcom-gdsc-regulator",
	.name="Qualcomm downstream GDSC regulator",
	.type=DRIVER_REG,
	.data_size=sizeof(qcom_gdsc_regulator),
	.probe=qcom_gdsc_probe,
	.remove=qcom_gdsc_remove,
	.of=qcom_gdsc_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_gdsc_driver);

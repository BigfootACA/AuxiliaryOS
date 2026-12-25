/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm on-chip reference voltage generator regulator. */

#define TAG "qcom-refgen"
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
#include<kernel/power/regulator.h>

#define REFGEN_REG_BIAS_EN       0x08U
#define REFGEN_BIAS_EN_MASK      0x07U
#define REFGEN_BIAS_EN_ENABLE    0x07U
#define REFGEN_BIAS_EN_DISABLE   0x06U
#define REFGEN_REG_BG_CTRL       0x14U
#define REFGEN_BG_CTRL_MASK      0x06U
#define REFGEN_BG_CTRL_ENABLE    0x06U
#define REFGEN_BG_CTRL_DISABLE   0x04U
#define REFGEN_REG_PWRDWN_CTRL5  0x80U
#define REFGEN_PWRDWN_ENABLE     BIT(0)
#define REFGEN_ENABLE_TIME_US    5U

typedef enum qcom_refgen_type{
	QCOM_REFGEN_SDM845,
	QCOM_REFGEN_SM8250,
}qcom_refgen_type;

typedef struct qcom_refgen{
	device*dev;
	uint8_t*base;
	qcom_refgen_type type;
	regulator_desc desc;
	regulator_dev*rdev;
}qcom_refgen;

static uint32_t refgen_read(qcom_refgen*refgen,unsigned offset){
	return mmio_read32(refgen->base+offset);
}

static void refgen_write(qcom_refgen*refgen,unsigned offset,uint32_t value){
	mmio_write32(refgen->base+offset,value);
}

static void refgen_update(qcom_refgen*refgen,unsigned offset,uint32_t mask,uint32_t value){
	refgen_write(refgen,offset,(refgen_read(refgen,offset)&~mask)|(value&mask));
}

static int qcom_refgen_enable(regulator_dev*rdev){
	qcom_refgen*refgen=regulator_get_drvdata(rdev);
	if(unlikely(!refgen))return EINVAL;
	if(refgen->type==QCOM_REFGEN_SDM845){
		refgen_update(refgen,REFGEN_REG_BG_CTRL,REFGEN_BG_CTRL_MASK,REFGEN_BG_CTRL_ENABLE);
		refgen_write(refgen,REFGEN_REG_BIAS_EN,REFGEN_BIAS_EN_ENABLE);
	}else refgen_update(refgen,REFGEN_REG_PWRDWN_CTRL5,REFGEN_PWRDWN_ENABLE,REFGEN_PWRDWN_ENABLE);
	usleep(REFGEN_ENABLE_TIME_US);
	return 0;
}

static int qcom_refgen_disable(regulator_dev*rdev){
	qcom_refgen*refgen=regulator_get_drvdata(rdev);
	if(unlikely(!refgen))return EINVAL;
	if(refgen->type==QCOM_REFGEN_SDM845){
		refgen_write(refgen,REFGEN_REG_BIAS_EN,REFGEN_BIAS_EN_DISABLE);
		refgen_update(refgen,REFGEN_REG_BG_CTRL,REFGEN_BG_CTRL_MASK,REFGEN_BG_CTRL_DISABLE);
	}else refgen_update(refgen,REFGEN_REG_PWRDWN_CTRL5,REFGEN_PWRDWN_ENABLE,0);
	return 0;
}

static int qcom_refgen_is_enabled(regulator_dev*rdev){
	qcom_refgen*refgen=regulator_get_drvdata(rdev);
	if(unlikely(!refgen))return -EINVAL;
	if(refgen->type==QCOM_REFGEN_SM8250)
		return !!(refgen_read(refgen,REFGEN_REG_PWRDWN_CTRL5)&REFGEN_PWRDWN_ENABLE);
	if((refgen_read(refgen,REFGEN_REG_BG_CTRL)&REFGEN_BG_CTRL_MASK)!=REFGEN_BG_CTRL_ENABLE)return 0;
	return (refgen_read(refgen,REFGEN_REG_BIAS_EN)&REFGEN_BIAS_EN_MASK)==REFGEN_BIAS_EN_ENABLE;
}

static const regulator_ops qcom_refgen_ops={
	.enable=qcom_refgen_enable,
	.disable=qcom_refgen_disable,
	.is_enabled=qcom_refgen_is_enabled,
};

static int qcom_refgen_probe(device*dev){
	qcom_refgen*refgen;
	regulator_config config;
	uintptr_t match_data;
	size_t required;
	if(unlikely(!dev||!(refgen=dev->data)||!dev->of.match||!dev->res))
		return EINVAL;
	match_data=(uintptr_t)dev->of.match->data;
	if(match_data>QCOM_REFGEN_SM8250)return ENODEV;
	refgen->dev=dev;
	refgen->type=(qcom_refgen_type)match_data;
	required=refgen->type==QCOM_REFGEN_SDM845?
		REFGEN_REG_BG_CTRL+sizeof(uint32_t):
		REFGEN_REG_PWRDWN_CTRL5+sizeof(uint32_t);
	if(dev->res->length<required)return ERANGE;
	refgen->base=(uint8_t*)(uintptr_t)dev->res->base;
	refgen->desc=(regulator_desc){.name="refgen",.ops=&qcom_refgen_ops};
	config=(regulator_config){
		.dev=dev,
		.of_node=&dev->of,
		.driver_data=refgen,
	};
	if(!(refgen->rdev=regulator_register(&refgen->desc,&config))){
		int r=errno;
		return r?r:EIO;
	}
	dev_info(dev,"Qualcomm %s REFGEN regulator",refgen->type==QCOM_REFGEN_SDM845?"SDM845":"SM8250");
	return 0;
}

static int qcom_refgen_remove(device*dev){
	qcom_refgen*refgen=dev?dev->data:NULL;
	int r;
	if(unlikely(!refgen||!refgen->rdev))return EINVAL;
	if((r=regulator_unregister(refgen->rdev))!=0)return r;
	refgen->rdev=NULL;
	return 0;
}

#define REFGEN_SDM845 ((const void*)(uintptr_t)QCOM_REFGEN_SDM845)
#define REFGEN_SM8250 ((const void*)(uintptr_t)QCOM_REFGEN_SM8250)

static of_match qcom_refgen_matches[]={
	{"qcom,refgen-regulator",REFGEN_SDM845},
	{"qcom,sc7180-refgen-regulator",REFGEN_SDM845},
	{"qcom,sc8180x-refgen-regulator",REFGEN_SDM845},
	{"qcom,sdm670-refgen-regulator",REFGEN_SDM845},
	{"qcom,sm8150-refgen-regulator",REFGEN_SDM845},
	{"qcom,sdm845-refgen-regulator",REFGEN_SDM845},
	{"qcom,qcs8300-refgen-regulator",REFGEN_SM8250},
	{"qcom,sa8775p-refgen-regulator",REFGEN_SM8250},
	{"qcom,sc7280-refgen-regulator",REFGEN_SM8250},
	{"qcom,sc8280xp-refgen-regulator",REFGEN_SM8250},
	{"qcom,sm6350-refgen-regulator",REFGEN_SM8250},
	{"qcom,sm6375-refgen-regulator",REFGEN_SM8250},
	{"qcom,sm8350-refgen-regulator",REFGEN_SM8250},
	{"qcom,sm8250-refgen-regulator",REFGEN_SM8250},
	{NULL,NULL},
};

static driver qcom_refgen_driver={
	.id="qcom-refgen",
	.name="Qualcomm REFGEN regulator",
	.type=DRIVER_REG,
	.data_size=sizeof(qcom_refgen),
	.probe=qcom_refgen_probe,
	.remove=qcom_refgen_remove,
	.of=qcom_refgen_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_refgen_driver);

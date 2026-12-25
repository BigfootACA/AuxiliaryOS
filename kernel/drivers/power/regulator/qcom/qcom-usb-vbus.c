/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC USB VBUS boost regulator. */

#define TAG "qcom-usb-vbus"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/spmi.h>

#define CMD_OTG                    0x40U
#define OTG_EN                     BIT(0)
#define OTG_CURRENT_LIMIT_CFG      0x52U
#define OTG_CURRENT_LIMIT_MASK     0x07U
#define OTG_CFG                    0x53U
#define OTG_EN_SRC_CFG             BIT(1)

static const int qcom_usb_vbus_current_limits[]={
	500000,1000000,1500000,2000000,2500000,3000000,
};

typedef struct qcom_usb_vbus{
	device*dev;
	spmi_device spmi;
	uint16_t base;
	regulator_desc desc;
	regulator_dev*rdev;
	uint8_t original_source;
	bool source_overridden;
}qcom_usb_vbus;

static int qcom_usb_vbus_read(qcom_usb_vbus*vbus,unsigned offset,uint8_t*value){
	if(unlikely(!vbus||!value||offset>UINT16_MAX-vbus->base))return EINVAL;
	return spmi_read(&vbus->spmi,(uint16_t)(vbus->base+offset),value,1);
}

static int qcom_usb_vbus_update(qcom_usb_vbus*vbus,unsigned offset,uint8_t mask,uint8_t value){
	if(unlikely(!vbus||offset>UINT16_MAX-vbus->base))return EINVAL;
	return spmi_update_bits(&vbus->spmi,(uint16_t)(vbus->base+offset),mask,value);
}

static int qcom_usb_vbus_restore_source(qcom_usb_vbus*vbus){
	int r;
	if(!vbus->source_overridden)return 0;
	r=qcom_usb_vbus_update(vbus,OTG_CFG,OTG_EN_SRC_CFG,vbus->original_source);
	if(!r)vbus->source_overridden=false;
	return r;
}

static int qcom_usb_vbus_enable(regulator_dev*rdev){
	qcom_usb_vbus*vbus=regulator_get_drvdata(rdev);
	return qcom_usb_vbus_update(vbus,CMD_OTG,OTG_EN,OTG_EN);
}

static int qcom_usb_vbus_disable(regulator_dev*rdev){
	qcom_usb_vbus*vbus=regulator_get_drvdata(rdev);
	return qcom_usb_vbus_update(vbus,CMD_OTG,OTG_EN,0);
}

static int qcom_usb_vbus_is_enabled(regulator_dev*rdev){
	qcom_usb_vbus*vbus=regulator_get_drvdata(rdev);
	uint8_t value;
	int r=qcom_usb_vbus_read(vbus,CMD_OTG,&value);
	return r?-r:!!(value&OTG_EN);
}

static int qcom_usb_vbus_get_current_limit(regulator_dev*rdev){
	qcom_usb_vbus*vbus=regulator_get_drvdata(rdev);
	uint8_t value;
	int r=qcom_usb_vbus_read(vbus,OTG_CURRENT_LIMIT_CFG,&value);
	if(r)return -r;
	value&=OTG_CURRENT_LIMIT_MASK;
	return value<ARRAY_SIZE(qcom_usb_vbus_current_limits)?
		qcom_usb_vbus_current_limits[value]:-EIO;
}

static int qcom_usb_vbus_set_current_limit(regulator_dev*rdev,int min_uA,int max_uA){
	qcom_usb_vbus*vbus=regulator_get_drvdata(rdev);
	for(unsigned i=0;i<ARRAY_SIZE(qcom_usb_vbus_current_limits);i++){
		int current=qcom_usb_vbus_current_limits[i];
		if(current<min_uA||current>max_uA)continue;
		return qcom_usb_vbus_update(vbus,OTG_CURRENT_LIMIT_CFG,OTG_CURRENT_LIMIT_MASK,(uint8_t)i);
	}
	return EINVAL;
}

static const regulator_ops qcom_usb_vbus_ops={
	.enable=qcom_usb_vbus_enable,
	.disable=qcom_usb_vbus_disable,
	.is_enabled=qcom_usb_vbus_is_enabled,
	.get_current_limit=qcom_usb_vbus_get_current_limit,
	.set_current_limit=qcom_usb_vbus_set_current_limit,
};

static int qcom_usb_vbus_probe(device*dev){
	qcom_usb_vbus*vbus;
	regulator_config config;
	uint32_t base;
	uint8_t value;
	int cleanup,r;
	if(unlikely(!dev||!(vbus=dev->data)||!dev->of.match))return EINVAL;
	memzero(vbus,sizeof(*vbus));
	vbus->dev=dev;
	if((r=spmi_device_init(dev,&vbus->spmi))!=0)return r;
	if((r=of_read_u32(&dev->of,"reg",&base))!=0)return r;
	if(base>UINT16_MAX-OTG_CFG)return ERANGE;
	vbus->base=(uint16_t)base;
	/* Select software control before publishing a boot-on regulator. */
	if((r=qcom_usb_vbus_read(vbus,OTG_CFG,&value))!=0)return r;
	vbus->original_source=value&OTG_EN_SRC_CFG;
	if((r=qcom_usb_vbus_update(vbus,OTG_CFG,OTG_EN_SRC_CFG,0))!=0)return r;
	vbus->source_overridden=true;
	vbus->desc=(regulator_desc){
		.name="usb_vbus",
		.ops=&qcom_usb_vbus_ops,
	};
	config=(regulator_config){
		.dev=dev,
		.of_node=&dev->of,
		.driver_data=vbus,
	};
	if(!(vbus->rdev=regulator_register(&vbus->desc,&config))){
		r=errno?:EIO;
		cleanup=qcom_usb_vbus_restore_source(vbus);
		if(cleanup)return cleanup;
		return r;
	}
	dev_info(dev,"registered Qualcomm PMIC USB VBUS regulator");
	return 0;
}

static int qcom_usb_vbus_remove(device*dev){
	qcom_usb_vbus*vbus=dev?dev->data:NULL;
	int r;
	if(unlikely(!vbus))return EINVAL;
	if(vbus->rdev){
		if((r=regulator_unregister(vbus->rdev))!=0)return r;
		vbus->rdev=NULL;
	}
	return qcom_usb_vbus_restore_source(vbus);
}

static of_match qcom_usb_vbus_matches[]={
	{"qcom,pm4125-vbus-reg",NULL},
	{"qcom,pm6150-vbus-reg",NULL},
	{"qcom,pm7250b-vbus-reg",NULL},
	{"qcom,pmi632-vbus-reg",NULL},
	{"qcom,pm8150b-vbus-reg",NULL},
	{NULL,NULL},
};

static driver qcom_usb_vbus_driver={
	.id="qcom-usb-vbus",
	.name="Qualcomm PMIC USB VBUS regulator",
	.type=DRIVER_REG,
	.data_size=sizeof(qcom_usb_vbus),
	.probe=qcom_usb_vbus_probe,
	.remove=qcom_usb_vbus_remove,
	.of=qcom_usb_vbus_matches,
};
REGISTER_DRIVER(qcom_usb_vbus_driver);

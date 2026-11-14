/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "axp20x-adc"
#include "axp20x.h"

#define AXP_ADC_SPEC(_type,_index,_reg,_scale,_offset,_label) {\
	.type=(_type),.index=(_index),.address=(_reg),\
	.flags=SENSOR_CH_RAW|SENSOR_CH_PROCESSED,.scale={(_scale),1},\
	.offset=(_offset),.label=(_label),\
}
#define AXP_ADC_GPIO(_index,_reg,_label) {\
	.type=SENSOR_TYPE_VOLTAGE,.index=(_index),.address=(_reg),\
	.flags=SENSOR_CH_PROCESSED,.scale={1,1},.label=(_label),\
}

static const struct sensor_channel_spec axp209_channels[]={
	AXP_ADC_SPEC(SENSOR_TYPE_VOLTAGE,0,0x56,1700,0,"acin_v"),
	AXP_ADC_SPEC(SENSOR_TYPE_CURRENT,0,0x58,625,0,"acin_i"),
	AXP_ADC_SPEC(SENSOR_TYPE_VOLTAGE,1,0x5a,1700,0,"vbus_v"),
	AXP_ADC_SPEC(SENSOR_TYPE_CURRENT,1,0x5c,375,0,"vbus_i"),
	AXP_ADC_SPEC(SENSOR_TYPE_TEMPERATURE,0,0x5e,100000,-1447,"pmic_temp"),
	AXP_ADC_GPIO(3,0x64,"gpio0_v"),
	AXP_ADC_GPIO(4,0x66,"gpio1_v"),
	AXP_ADC_SPEC(SENSOR_TYPE_VOLTAGE,5,0x7e,1400,0,"ipsout_v"),
	AXP_ADC_SPEC(SENSOR_TYPE_VOLTAGE,6,0x78,1100,0,"batt_v"),
	AXP_ADC_SPEC(SENSOR_TYPE_CURRENT,2,0x7a,500,0,"batt_chrg_i"),
	AXP_ADC_SPEC(SENSOR_TYPE_CURRENT,3,0x7c,500,0,"batt_dischrg_i"),
	AXP_ADC_SPEC(SENSOR_TYPE_VOLTAGE,2,0x62,800,0,"ts_v"),
};

static const struct sensor_channel_spec axp221_channels[]={
	AXP_ADC_SPEC(SENSOR_TYPE_TEMPERATURE,0,0x56,100000,-2677,"pmic_temp"),
	AXP_ADC_SPEC(SENSOR_TYPE_VOLTAGE,1,0x78,1100,0,"batt_v"),
	AXP_ADC_SPEC(SENSOR_TYPE_CURRENT,1,0x7a,1000,0,"batt_chrg_i"),
	AXP_ADC_SPEC(SENSOR_TYPE_CURRENT,2,0x7c,1000,0,"batt_dischrg_i"),
	AXP_ADC_SPEC(SENSOR_TYPE_VOLTAGE,0,0x58,800,0,"ts_v"),
};

typedef struct axp20x_adc{
	axp20x_data*pmic;
	struct sensor_device sensor;
	uint8_t saved1,saved2;
	bool enabled1,enabled2;
}axp20x_adc;

static int axp20x_adc_read(struct sensor_device*sensor,unsigned index,int64_t*value){
	axp20x_adc*adc=sensor?sensor->private:NULL;
	const struct sensor_channel_spec*spec;
	uint8_t high,low,range;
	unsigned bits;
	int r;
	if(!adc||!value||index>=sensor->nchannels)return EINVAL;
	spec=&sensor->channels[index];
	bits=adc->pmic->variant==AXP20X_VARIANT_209&&spec->address==0x7c?5:4;
	if((r=axp20x_read(adc->pmic,spec->address,&high))!=0)return r;
	if((r=axp20x_read(adc->pmic,spec->address+1,&low))!=0)return r;
	*value=((uint32_t)high<<bits)|(low&((1U<<bits)-1U));
	if(adc->pmic->variant==AXP20X_VARIANT_209&&(index==5||index==6)){
		if((r=axp20x_read(adc->pmic,0x85,&range))!=0)return r;
		*value=*value*500+((range&BIT(index-5))?700000:0);
	}
	return 0;
}

static const struct sensor_ops axp20x_adc_ops={.read=axp20x_adc_read};

static int axp20x_adc_remove(device*dev){
	axp20x_adc*adc=dev?dev->data:NULL;
	int r;
	if(!adc||!adc->pmic)return 0;
	sensor_device_unregister(&adc->sensor);
	if(adc->enabled2){
		if((r=axp20x_update_bits(adc->pmic,AXP20X_ADC_ENABLE_2,0x8c,adc->saved2))!=0)return r;
		adc->enabled2=false;
	}
	if(adc->enabled1){
		uint8_t mask=adc->pmic->variant==AXP20X_VARIANT_209?0xff:0xe1;
		if((r=axp20x_update_bits(adc->pmic,AXP20X_ADC_ENABLE_1,mask,adc->saved1))!=0)return r;
		adc->enabled1=false;
	}
	adc->pmic=NULL;
	return 0;
}

static int axp20x_adc_probe(device*dev){
	axp20x_adc*adc=dev?dev->data:NULL;
	axp20x_data*pmic;
	uint8_t mask;
	int r,cleanup;
	if(!adc||!dev->parent||!dev->parent->driver||
		strcmp(dev->parent->driver->id,"axp20x-i2c"))return ENODEV;
	pmic=dev->parent->data;
	if(!pmic||!pmic->client)return EPROBE_DEFER;
	if((pmic->variant==AXP20X_VARIANT_209&&
		!of_is_compatible(&dev->of,"x-powers,axp209-adc"))||
		(pmic->variant==AXP20X_VARIANT_221&&
		!of_is_compatible(&dev->of,"x-powers,axp221-adc")))return EINVAL;
	adc->pmic=pmic;
	mask=pmic->variant==AXP20X_VARIANT_209?0xff:0xe1;
	if((r=axp20x_read(pmic,AXP20X_ADC_ENABLE_1,&adc->saved1))!=0)goto fail;
	if((r=axp20x_update_bits(pmic,AXP20X_ADC_ENABLE_1,mask,mask))!=0)goto fail;
	adc->enabled1=true;
	if(pmic->variant==AXP20X_VARIANT_209){
		if((r=axp20x_read(pmic,AXP20X_ADC_ENABLE_2,&adc->saved2))!=0)goto fail;
		if((r=axp20x_update_bits(pmic,AXP20X_ADC_ENABLE_2,0x8c,0x8c))!=0)goto fail;
		adc->enabled2=true;
	}
	adc->sensor=(struct sensor_device){
		.name=dev->id,.dev=dev,.ops=&axp20x_adc_ops,.class=SENSOR_CLASS_POWER,.private=adc,
		.channels=pmic->variant==AXP20X_VARIANT_209?axp209_channels:axp221_channels,
		.nchannels=pmic->variant==AXP20X_VARIANT_209?ARRAY_SIZE(axp209_channels):ARRAY_SIZE(axp221_channels),
	};
	if((r=sensor_device_register(&adc->sensor))!=0)goto fail;
	return 0;
fail:
	cleanup=axp20x_adc_remove(dev);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:r;
}

static of_match axp20x_adc_matches[]={
	{"x-powers,axp209-adc",NULL},
	{"x-powers,axp221-adc",NULL},
	{NULL,NULL},
};

static driver axp20x_adc_driver={
	.id="axp20x-adc",.name="AXP20x ADC",.type=DRIVER_GENERIC,
	.data_size=sizeof(axp20x_adc),.probe=axp20x_adc_probe,.remove=axp20x_adc_remove,
	.of=axp20x_adc_matches,
};
REGISTER_DRIVER(axp20x_adc_driver);

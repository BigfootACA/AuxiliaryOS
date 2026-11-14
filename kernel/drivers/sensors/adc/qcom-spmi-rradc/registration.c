/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-spmi-rradc"
#include"rradc.h"

static int rradc_configure_batt_id_delay(qcom_rradc*chip){
	fdt tree=of_node_get_fdt(&chip->dev->of);
	uint32_t delay;
	unsigned index;
	int length;
	if(!tree)return ENODEV;
	if(!fdt_getprop(tree,chip->dev->of.node,"qcom,batt-id-delay-ms",&length))return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length!=(int)sizeof(fdt32_t)||of_read_u32(&chip->dev->of,"qcom,batt-id-delay-ms",&delay)<0)return EINVAL;
	for(index=0;index<ARRAY_SIZE(rradc_batt_id_delays);index++)
		if(rradc_batt_id_delays[index]==delay)break;
	if(index==ARRAY_SIZE(rradc_batt_id_delays))return EINVAL;
	return rradc_update(chip,RR_ADC_BATT_ID_CFG,RR_ADC_BATT_ID_SETTLE_MASK,(uint8_t)(index<<5));
}

static void rradc_cleanup(qcom_rradc*chip){
	if(!chip)return;
	sensor_device_unregister(&chip->sensor);
}

static int rradc_sensor_register(qcom_rradc*chip){
	for(unsigned i=0;i<RR_ADC_CHAN_MAX;i++){
		enum sensor_type type;
		struct sensor_channel_spec*spec=&chip->sensor_channels[i];
		int r=rradc_get_type(i,&type);
		if(r)return r;
		spec->type=type;
		spec->index=(uint16_t)i;
		spec->address=i;
		spec->label=rradc_channels[i].label;
		spec->flags=SENSOR_CH_PROCESSED;
		spec->scale=(struct sensor_scale){1,1};
	}
	chip->sensor=(struct sensor_device){
		.name=chip->dev->id,.dev=chip->dev,.ops=&rradc_sensor_ops,
		.channels=chip->sensor_channels,.nchannels=RR_ADC_CHAN_MAX,
		.class=SENSOR_CLASS_ADC,.private=chip,
	};
	return sensor_device_register(&chip->sensor);
}

static int rradc_probe(device*dev){
	qcom_rradc*chip;
	uint32_t base;
	const char*variant="generic";
	int r;
	if(unlikely(!dev||!(chip=dev->data)||!dev->of.match))return ENODEV;
	chip->dev=dev;
	if(of_read_u32(&dev->of,"reg",&base)!=0||base>UINT16_MAX)return EINVAL;
	chip->base=(uint16_t)base;
	if((r=spmi_device_init(dev,&chip->spmi))!=0)return r;
	mutex_init(&chip->lock,"qcom-spmi-rradc");
	if((r=rradc_configure_batt_id_delay(chip))!=0)return r;
	errno=0;
	chip->pmic=qcom_pmic_get(dev);
	if(!chip->pmic)return errno?:EPROBE_DEFER;
	if(chip->pmic->subtype==PMI8998_SUBTYPE)variant="PMI8998";
	else if(chip->pmic->subtype==PM660_SUBTYPE)variant="PM660";
	if((r=rradc_sensor_register(chip))!=0){
		rradc_cleanup(chip);
		return r;
	}
	dev_info(dev,"Qualcomm %s RRADC (%u channels)",variant,(unsigned)ARRAY_SIZE(rradc_channels));
	return 0;
}

static int rradc_remove(device*dev){
	qcom_rradc*chip=dev?dev->data:NULL;
	if(unlikely(!chip))return EINVAL;
	sensor_device_unregister(&chip->sensor);
	return 0;
}

static of_match rradc_matches[]={
	{"qcom,rradc",NULL},
	{"qcom,pm660-rradc",NULL},
	{"qcom,pmi8998-rradc",NULL},
	{NULL,NULL},
};

static driver rradc_driver={
	.id="qcom-spmi-rradc",
	.name="Qualcomm SPMI PMIC RRADC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_rradc),
	.probe=rradc_probe,
	.remove=rradc_remove,
	.of=rradc_matches,
};
REGISTER_DRIVER(rradc_driver);

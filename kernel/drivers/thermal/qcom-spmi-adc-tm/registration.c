/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC ADC thermal monitor registration. */

#define TAG "qcom-spmi-adc-tm"
#include"qcom-spmi-adc-tm.h"
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<kernel/core/irq.h>

static int qcom_adc_tm_probe(device*dev){
	qcom_spmi_adc_tm*tm;
	const qcom_adc_tm_variant*variant;
	uint32_t base;
	irq_type type;
	int r;
	if(unlikely(!dev||!(tm=dev->data)||!dev->of.match||!(variant=dev->of.match->data)))RET(ENODEV);
	memzero(tm,sizeof(*tm));
	tm->variant=variant;
	tm->dev=dev;
	if(of_read_u32(&dev->of,"reg",&base)!=0||base>UINT16_MAX)RET(EINVAL);
	tm->base=(uint16_t)base;
	if((r=spmi_device_init(dev,&tm->spmi))!=0)return r;
	mutex_init(&tm->lock,"qcom-spmi-adc-tm");
	if((r=qcom_adc_tm_parse(tm))!=0)goto fail;
	if((r=qcom_adc_tm_init(tm))!=0)goto fail;
	if((r=of_irq_get(&dev->of,0,&tm->irq,&type))!=0)goto fail;
	if((r=irq_register(tm->irq,qcom_adc_tm_irq,tm,"qcom-spmi-adc-tm"))!=0)goto fail;
	tm->irq_registered=true;
	tm->thermal=(thermal_device){
		.name=dev->id,
		.dev=dev,
		.ops=&qcom_adc_tm_ops,
		.private=tm,
		.channel_base=0,
		.channels=tm->variant->downstream_binding?0xc0U:QCOM_ADC_TM_NUM_CHANNELS,
	};
	if((r=thermal_device_register(&tm->thermal))!=0)goto fail;
	irq_enable(tm->irq);
	dev_info(
		dev,
		"Qualcomm ADC-TM%s (%u configured channel%s)",
		tm->variant->generation==QCOM_ADC_TM5_GEN2?"5 gen2":tm->variant->generation==QCOM_ADC_TM_HC?" high-current":"5",
		tm->channel_count,tm->channel_count==1?"":"s"
	);
	return 0;
fail:
	qcom_adc_tm_cleanup(tm);
	return r;
}

static of_match qcom_adc_tm_matches[]={
	{"qcom,spmi-adc-tm5",&qcom_adc_tm5_variant},
	{"qcom,spmi-adc-tm-hc",&qcom_adc_tm_hc_variant},
	{"qcom,spmi-adc-tm5-gen2",&qcom_adc_tm5_gen2_variant},
	{"qcom,qpnp-adc-tm-hc",&qcom_adc_tm_hc_downstream_variant},
	{NULL,NULL},
};

static int qcom_adc_tm_remove(device*dev){
	qcom_spmi_adc_tm*tm=dev?dev->data:NULL;
	if(unlikely(!tm))return EINVAL;
	return qcom_adc_tm_cleanup(tm);
}

static driver qcom_adc_tm_driver={
	.id="qcom-spmi-adc-tm",
	.name="Qualcomm SPMI PMIC ADC thermal monitor",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_spmi_adc_tm),
	.probe=qcom_adc_tm_probe,
	.remove=qcom_adc_tm_remove,
	.of=qcom_adc_tm_matches,
	.features={.irq=true},
};

REGISTER_DRIVER(qcom_adc_tm_driver);

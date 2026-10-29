// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm SPMI PMIC legacy VADC probe and IRQ handling. */

#include"qcom-spmi-vadc.h"

bool qcom_vadc_irq(unsigned irq,void*arg){
	qcom_spmi_vadc*adc=arg;
	(void)irq;
	if(unlikely(!adc))return false;
	complete(&adc->complete);
	return true;
}

static int qcom_vadc_cleanup(qcom_spmi_vadc*adc){
	int r;
	if(!adc)return 0;
	if(adc->adc.registered&&(r=adc_device_unregister(&adc->adc))!=0)return r;
	if(adc->irq_registered){
		irq_disable(adc->irq);
		irq_unregister_handler(adc->irq,qcom_vadc_irq,adc);
	}
	adc->irq_registered=false;
	free(adc->channels);
	adc->channels=NULL;
	adc->channel_count=0;
	return 0;
}

int qcom_vadc_probe(device*dev){
	qcom_spmi_vadc*adc;
	uint32_t base;
	irq_type type=IRQ_TYPE_NONE;
	fdt tree;
	bool has_irq;
	int r;
	if(unlikely(!dev||!(adc=dev->data)))RET(ENODEV);
	if((tree=device_get_fdt(dev))==NULL)RET(ENODEV);
	adc->dev=dev;
	if(fdt_getprop_u32(tree,dev->of.node,"reg",0,&base)<0||
		base>UINT16_MAX-(VADC_DATA+1U))RET(EINVAL);
	adc->base=(uint16_t)base;
	if((r=spmi_device_init(dev,&adc->spmi))!=0)return r;
	mutex_init(&adc->lock,"qcom-spmi-vadc");
	completion_init(&adc->complete,"qcom-spmi-vadc-eoc");
	if((r=qcom_vadc_check_revision(adc))!=0)goto fail;
	if((r=qcom_vadc_parse_channels(adc))!=0)goto fail;
	has_irq=fdt_getprop(tree,dev->of.node,"interrupts",NULL)||
		fdt_getprop(tree,dev->of.node,"interrupts-extended",NULL);
	r=of_irq_get(&dev->of,0,&adc->irq,&type);
	if(r&&has_irq)goto fail;
	if(r==0){
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(adc->irq,type))!=0&&r!=ENOTSUP)goto fail;
		if((r=irq_register(adc->irq,qcom_vadc_irq,adc,"qcom-spmi-vadc"))!=0)goto fail;
		adc->irq_registered=true;
		irq_enable(adc->irq);
		r=0;
	}else adc->poll_eoc=true;
	if((r=qcom_vadc_reset(adc))!=0)goto fail;
	if((r=qcom_vadc_measure_ref(adc))!=0)goto fail;
	adc->adc=(adc_device){
		.name=dev->id,
		.dev=dev,
		.ops=&qcom_vadc_ops,
		.private=adc,
		.channels=VADC_CHAN_MAX+1U,
		.resolution=16,
		.reference_uv=1875000,
	};
	if((r=adc_device_register(&adc->adc))!=0)goto fail;
	dev_info(dev,"Qualcomm PMIC VADC (%u channels, %s EOC)",
		adc->channel_count,adc->irq_registered?"IRQ":"polled");
	return 0;
fail:
	(void)qcom_vadc_cleanup(adc);
	return r;
}

int qcom_vadc_remove(device*dev){
	qcom_spmi_vadc*adc=dev?dev->data:NULL;
	int r;
	if(unlikely(!adc))return EINVAL;
	if((r=qcom_vadc_cleanup(adc))!=0)return r;
	adc->base=0;
	return 0;
}

static of_match qcom_vadc_matches[]={
	OF_MATCH("qcom,spmi-vadc",NULL),
	{NULL,NULL},
};

static driver qcom_vadc_driver={
	.id="qcom-spmi-vadc",
	.name="Qualcomm SPMI PMIC legacy VADC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_spmi_vadc),
	.probe=qcom_vadc_probe,
	.remove=qcom_vadc_remove,
	.of=qcom_vadc_matches,
	.features={.irq=true},
};
REGISTER_DRIVER(qcom_vadc_driver);

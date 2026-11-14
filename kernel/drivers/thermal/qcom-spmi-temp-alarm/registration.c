/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm QPNP PMIC temperature alarm registration. */

#define TAG "qcom-spmi-temp-alarm"
#include"qcom-spmi-temp-alarm.h"
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/irq.h>

static int qpnp_tm_probe(device*dev){
	qpnp_tm_chip*chip;
	fdt tree;
	uint32_t channel;
	uint32_t base;
	irq_type type;
	int len;
	int r;
	if(unlikely(!dev||!(chip=dev->data)))return EINVAL;
	memzero(chip,sizeof(*chip));
	chip->dev=dev;
	spinlock_init(&chip->lock);
	if(of_read_u32(&dev->of,"reg",&base)!=0||base>UINT16_MAX)return EINVAL;
	chip->base=(uint16_t)base;
	if((r=spmi_device_init(dev,&chip->spmi))!=0)return r;
	if((r=qpnp_tm_identify(chip))!=0)return r;
	tree=device_get_fdt(dev);
	if(tree&&fdt_getprop(tree,dev->of.node,"io-channels",&len)){
		chip->adc=sensor_channel_get(dev,"thermal");
		if(!chip->adc)return errno?:EPROBE_DEFER;
	}else if(tree&&fdt_getprop(tree,dev->of.node,"qcom,temp_alarm-vadc",&len)){
		if(of_read_u32(&dev->of,"qcom,channel-num",&channel)!=0)return EINVAL;
		chip->adc=sensor_channel_get_prop(dev,"qcom,temp_alarm-vadc",channel);
		if(!chip->adc)return errno?:EPROBE_DEFER;
	}
	if((r=qpnp_tm_threshold_init(chip))!=0)goto fail;
	if((r=qpnp_tm_configure_trips(chip))!=0)goto fail;
	chip->thermal=(thermal_device){
		.name=dev->id,
		.dev=dev,
		.ops=&qpnp_tm_ops,
		.private=chip,
		.channel_base=0,
		.channels=1,
	};
	if((r=thermal_device_register(&chip->thermal))!=0)goto fail;
	if((r=of_irq_get(&dev->of,0,&chip->irq,&type))!=0)goto fail;
	if((r=irq_register(chip->irq,qpnp_tm_irq,chip,"qcom-spmi-temp-alarm"))!=0)goto fail;
	chip->irq_registered=true;
	irq_enable(chip->irq);
	dev_info(
		dev,
		"Qualcomm PMIC temperature alarm subtype %#x revision %u.%u%s",
		chip->subtype,chip->dig_major,chip->dig_minor,chip->adc?" with ADC":""
	);
	return 0;
fail:
	qpnp_tm_cleanup(chip);
	return r;
}

static of_match qpnp_tm_matches[]={
	{"qcom,spmi-temp-alarm",NULL},
	{"qcom,qpnp-temp-alarm",NULL},
	{NULL,NULL},
};

static int qpnp_tm_remove(device*dev){
	qpnp_tm_chip*chip=dev?dev->data:NULL;
	if(unlikely(!chip))return EINVAL;
	return qpnp_tm_cleanup(chip);
}

static driver qpnp_tm_driver={
	.id="qcom-spmi-temp-alarm",
	.name="Qualcomm QPNP PMIC temperature alarm",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qpnp_tm_chip),
	.probe=qpnp_tm_probe,
	.remove=qpnp_tm_remove,
	.of=qpnp_tm_matches,
	.features={.irq=true},
};

REGISTER_DRIVER(qpnp_tm_driver);

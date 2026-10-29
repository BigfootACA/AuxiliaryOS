/* SPDX-License-Identifier: GPL-2.0-only */
/* Rescaled ADC channel for a resistor voltage divider. */

#define TAG "voltage-divider"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/sensors/adc.h>

typedef struct voltage_divider{
	device*dev;
	adc_channel*input;
	adc_device adc;
	uint32_t full_ohms;
	uint32_t output_ohms;
}voltage_divider;

static int divider_read_raw(adc_device*adc,unsigned channel,uint32_t*value){
	voltage_divider*d=adc?adc->private:NULL;
	if(unlikely(!d||channel))RET(ERANGE);
	return adc_read_raw(d->input,value);
}

static int divider_read_processed(adc_device*adc,unsigned channel,int*value){
	voltage_divider*d=adc?adc->private:NULL;
	uint64_t scaled;
	uint32_t uv;
	int r;
	if(unlikely(!d||!value||channel))RET(ERANGE);
	if((r=adc_read_uv(d->input,&uv))!=0)return r;
	scaled=(uint64_t)uv*d->full_ohms/d->output_ohms;
	if(scaled>INT_MAX)RET(ERANGE);
	*value=(int)scaled;
	return 0;
}

static int divider_get_type(adc_device*adc,unsigned channel,adc_channel_type*type){
	if(unlikely(!adc||!type||channel))RET(ERANGE);
	*type=ADC_CHANNEL_VOLTAGE;
	return 0;
}

static const adc_ops divider_ops={
	.read_raw=divider_read_raw,
	.read_processed=divider_read_processed,
	.get_type=divider_get_type,
};

static int divider_probe(device*dev){
	voltage_divider*d;
	int r;
	if(unlikely(!dev||!(d=dev->data)))RET(EINVAL);
	d->dev=dev;
	if((r=of_read_u32(&dev->of,"full-ohms",&d->full_ohms))!=0)return r;
	if((r=of_read_u32(&dev->of,"output-ohms",&d->output_ohms))!=0)return r;
	if(!d->full_ohms||!d->output_ohms||d->output_ohms>d->full_ohms)RET(EINVAL);
	errno=0,d->input=adc_get_index(dev,0);
	if(!d->input)return errno?:EPROBE_DEFER;
	d->adc=(adc_device){
		.name=dev->id,
		.dev=dev,
		.ops=&divider_ops,
		.private=d,
		.channels=1,
		.resolution=32,
	};
	if((r=adc_device_register(&d->adc))!=0)goto fail_input;
	dev_info(dev,"voltage divider %u/%u ohms on ADC channel",d->full_ohms,d->output_ohms);
	return 0;
	fail_input:
	adc_put(d->input);
	d->input=NULL;
	return r;
}

static int divider_remove(device*dev){
	voltage_divider*d=dev?dev->data:NULL;
	int r;
	if(!d||!d->input)return 0;
	if((r=adc_device_unregister(&d->adc))!=0)return r;
	adc_put(d->input);
	d->input=NULL;
	return 0;
}

static of_match divider_matches[]={
	{"voltage-divider",NULL},
	{NULL,NULL},
};

static driver divider_driver={
	.id="voltage-divider",
	.name="ADC voltage divider",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(voltage_divider),
	.probe=divider_probe,
	.remove=divider_remove,
	.of=divider_matches,
};
REGISTER_DRIVER(divider_driver);

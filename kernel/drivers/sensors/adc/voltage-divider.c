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
#include<kernel/sensors/sensor.h>

typedef struct voltage_divider{
	device*dev;
	struct sensor_channel*input;
	struct sensor_device sensor;
	uint32_t full_ohms;
	uint32_t output_ohms;
}voltage_divider;

static int divider_read(struct sensor_device*sensor,unsigned channel,int64_t*value){
	voltage_divider*d=sensor?sensor->private:NULL;
	uint64_t magnitude,whole,remainder,scaled,limit;
	int64_t input;
	int r;
	if(unlikely(!d||!value||channel))RET(ERANGE);
	if((r=sensor_channel_read(d->input,&input))!=0)return r;
	magnitude=input<0?(uint64_t)(-(input+1))+1:(uint64_t)input;
	whole=magnitude/d->output_ohms;
	remainder=magnitude%d->output_ohms;
	limit=input<0?(uint64_t)INT64_MAX+1:INT64_MAX;
	if(whole>limit/d->full_ohms)RET(ERANGE);
	scaled=whole*d->full_ohms;
	remainder=remainder*d->full_ohms/d->output_ohms;
	if(remainder>limit-scaled)RET(ERANGE);
	scaled+=remainder;
	*value=input<0?(scaled==(uint64_t)INT64_MAX+1?INT64_MIN:-(int64_t)scaled):(int64_t)scaled;
	return 0;
}

static const struct sensor_channel_spec divider_channel={
	.type=SENSOR_TYPE_VOLTAGE,
	.flags=SENSOR_CH_PROCESSED,
	.scale={1,1},
};

static const struct sensor_ops divider_ops={
	.read=divider_read,
};

static int divider_probe(device*dev){
	voltage_divider*d;
	enum sensor_type type;
	uint32_t flags;
	int r;
	if(unlikely(!dev||!(d=dev->data)))RET(EINVAL);
	d->dev=dev;
	if((r=of_read_u32(&dev->of,"full-ohms",&d->full_ohms))!=0)return r;
	if((r=of_read_u32(&dev->of,"output-ohms",&d->output_ohms))!=0)return r;
	if(!d->full_ohms||!d->output_ohms||d->output_ohms>d->full_ohms)RET(EINVAL);
	errno=0,d->input=sensor_channel_get_index(dev,0);
	if(!d->input)return errno?:EPROBE_DEFER;
	if((r=sensor_channel_get_info(d->input,&type,&flags))!=0)goto fail_input;
	if(type!=SENSOR_TYPE_VOLTAGE||!(flags&SENSOR_CH_PROCESSED)){
		r=EINVAL;
		goto fail_input;
	}
	d->sensor=(struct sensor_device){
		.name=dev->id,
		.dev=dev,
		.ops=&divider_ops,
		.private=d,
		.channels=&divider_channel,
		.nchannels=1,
		.class=SENSOR_CLASS_ADC,
	};
	if((r=sensor_device_register(&d->sensor))!=0)goto fail_input;
	dev_info(dev,"voltage divider %u/%u ohms on ADC channel",d->full_ohms,d->output_ohms);
	return 0;
	fail_input:
	sensor_channel_put(d->input);
	d->input=NULL;
	return r;
}

static int divider_remove(device*dev){
	voltage_divider*d=dev?dev->data:NULL;
	if(!d||!d->input)return 0;
	sensor_device_unregister(&d->sensor);
	sensor_channel_put(d->input);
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

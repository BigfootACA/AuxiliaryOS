/* SPDX-License-Identifier: GPL-2.0-only */
/* IIO/ADC channels exported through the generic hardware-monitor class. */

#define TAG "iio-hwmon"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/sensors/sensor.h>
#include<kernel/sensors/hwmon.h>

typedef struct iio_hwmon{
	device*dev;
	struct sensor_channel**channels;
	hwmon_channel_info*info;
	char**labels;
	char*name;
	size_t count;
	hwmon_device hwmon;
}iio_hwmon;

static int iio_hwmon_type(enum sensor_type type,hwmon_sensor_type*result){
	switch(type){
		case SENSOR_TYPE_VOLTAGE:*result=HWMON_SENSOR_VOLTAGE;break;
		case SENSOR_TYPE_TEMPERATURE:*result=HWMON_SENSOR_TEMPERATURE;break;
		case SENSOR_TYPE_CURRENT:*result=HWMON_SENSOR_CURRENT;break;
		case SENSOR_TYPE_POWER:*result=HWMON_SENSOR_POWER;break;
		case SENSOR_TYPE_HUMIDITY:*result=HWMON_SENSOR_HUMIDITY;break;
		case SENSOR_TYPE_RESISTANCE:*result=HWMON_SENSOR_RESISTANCE;break;
		default:return EINVAL;
	}
	return 0;
}

static int iio_hwmon_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	iio_hwmon*state=hwmon?hwmon->private:NULL;
	int r;
	if(unlikely(!state||!value||channel>=state->count))return EINVAL;
	if((r=sensor_channel_read(state->channels[channel],value))!=0)return r;
	switch(state->info[channel].type){
		case HWMON_SENSOR_POWER:break;
		case HWMON_SENSOR_RESISTANCE:*value/=1000000;break;
		default:*value/=1000;break;
	}
	return 0;
}

static const hwmon_ops iio_hwmon_ops={.read=iio_hwmon_read};

static void iio_hwmon_free(iio_hwmon*state){
	if(!state)return;
	for(size_t i=0;i<state->count;i++){
		if(state->channels&&state->channels[i])
			sensor_channel_put(state->channels[i]);
		if(state->labels)free(state->labels[i]);
	}
	free(state->labels);
	free(state->info);
	free(state->channels);
	state->labels=NULL;
	state->info=NULL;
	state->channels=NULL;
	state->count=0;
	free(state->name);
	state->name=NULL;
}

static int iio_hwmon_probe(device*dev){
	iio_hwmon*state;
	enum sensor_type type;
	uint32_t flags;
	unsigned numbers[HWMON_SENSOR_MAX]={0};
	int count,r;
	if(unlikely(!dev||!(state=dev->data)))return EINVAL;
	state->dev=dev;
	count=of_count_phandle_with_args(
		&dev->of,
		"io-channels",
		"#io-channel-cells"
	);
	if(count<=0)return count<0?-count:EINVAL;
	state->count=(size_t)count;
	state->channels=zalloc(state->count*sizeof(*state->channels));
	state->info=zalloc(state->count*sizeof(*state->info));
	state->labels=zalloc(state->count*sizeof(*state->labels));
	if(!state->channels||!state->info||!state->labels){
		r=ENOMEM;
		goto fail;
	}
	for(size_t i=0;i<state->count;i++){
		errno=0;
		state->channels[i]=sensor_channel_get_index(dev,(unsigned)i);
		if(!state->channels[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=sensor_channel_get_info(state->channels[i],&type,&flags))!=0)goto fail;
		if(!(flags&SENSOR_CH_PROCESSED)){r=EINVAL;goto fail;}
		if((r=iio_hwmon_type(type,&state->info[i].type))!=0)goto fail;
		state->info[i].number=++numbers[state->info[i].type];
		state->labels[i]=of_read_string_index(
			&dev->of,
			"io-channel-names",
			(int)i,
			NULL
		);
		state->info[i].label=state->labels[i];
	}
	state->name=of_read_string(&dev->of,"hwmon-name",NULL);
	if(!state->name)state->name=of_get_name(&dev->of,NULL);
	if(!state->name){
		r=ENOMEM;
		goto fail;
	}
	for(char*at=state->name;*at;at++)if(*at=='-')*at='_';
	state->hwmon=(hwmon_device){
		.name=state->name,
		.dev=dev,
		.ops=&iio_hwmon_ops,
		.private=state,
		.channel_info=state->info,
		.channel_count=state->count,
	};
	if((r=hwmon_device_register(&state->hwmon))!=0)goto fail;
	dev_info(dev,"registered %zu ADC hardware-monitor channels",state->count);
	return 0;
fail:
	iio_hwmon_free(state);
	return r;
}

static int iio_hwmon_remove(device*dev){
	iio_hwmon*state=dev?dev->data:NULL;
	int r;
	if(!state)return 0;
	if(state->hwmon.registered&&(r=hwmon_device_unregister(&state->hwmon))!=0)return r;
	iio_hwmon_free(state);
	return 0;
}

static of_match iio_hwmon_matches[]={
	{"iio-hwmon",NULL},
	{NULL,NULL},
};

static driver iio_hwmon_driver={
	.id="iio-hwmon",
	.name="IIO ADC hardware monitor",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(iio_hwmon),
	.probe=iio_hwmon_probe,
	.remove=iio_hwmon_remove,
	.of=iio_hwmon_matches,
};
REGISTER_DRIVER(iio_hwmon_driver);

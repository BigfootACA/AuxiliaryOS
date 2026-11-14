/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* ADC resistor-ladder keys, based on Linux drivers/input/keyboard/adc-keys.c. */

#define TAG "adc-keys"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/sensors/sensor.h>
#include<kernel/interaction/input/input.h>

#define ADC_KEYS_DEFAULT_POLL_MS 100U
#define ADC_KEYS_REPEAT_DELAY_MS 250U
#define ADC_KEYS_REPEAT_PERIOD_MS 33U

typedef struct adc_key{
	uint32_t threshold_uv;
	uint32_t code;
}adc_key;

typedef struct adc_keys{
	device*dev;
	struct sensor_channel*channel;
	adc_key*map;
	unsigned count;
	uint32_t keyup_uv;
	uint32_t poll_ms;
	uint32_t last_key;
	bool autorepeat;
	task*worker;
	bool stopping;
	bool input_registered;
	input_dev input;
}adc_keys;

static uint64_t adc_keys_difference(uint32_t a,uint32_t b){
	return a>b?(uint64_t)a-b:(uint64_t)b-a;
}

static uint32_t adc_keys_sample(adc_keys*keys){
	uint64_t closest=UINT64_MAX,diff;
	int64_t sample;
	uint32_t value,key=0;
	unsigned i;
	if(sensor_channel_read(keys->channel,&sample)!=0||sample<0||sample>UINT32_MAX)return 0;
	value=(uint32_t)sample;
	for(i=0;i<keys->count;i++){
		diff=adc_keys_difference(keys->map[i].threshold_uv,value);
		if(diff<closest){
			closest=diff;
			key=keys->map[i].code;
		}
	}
	if(adc_keys_difference(keys->keyup_uv,value)<closest)key=0;
	return key;
}

static void adc_keys_report(adc_keys*keys,uint32_t key){
	if(keys->last_key==key)return;
	if(keys->last_key)input_report_key(&keys->input,keys->last_key,false);
	if(key)input_report_key(&keys->input,key,true);
	input_sync(&keys->input);
	keys->last_key=key;
}

static int adc_keys_worker(void*arg){
	adc_keys*keys=arg;
	while(!__atomic_load_n(&keys->stopping,__ATOMIC_ACQUIRE)){
		task_msleep(keys->poll_ms);
		if(__atomic_load_n(&keys->stopping,__ATOMIC_ACQUIRE))break;
		adc_keys_report(keys,adc_keys_sample(keys));
	}
	return 0;
}

static int adc_keys_stop(adc_keys*keys){
	int r;
	if(!keys||!keys->worker)return 0;
	__atomic_store_n(&keys->stopping,true,__ATOMIC_RELEASE);
	(void)task_wake(keys->worker);
	do{
		r=task_join(keys->worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	keys->worker=NULL;
	return 0;
}

static int adc_keys_count_children(device*dev,fdt tree){
	of_node node;
	int child,count=0;
	for(
		child=fdt_first_subnode(tree,dev->of.node);child>=0;
		child=fdt_next_subnode(tree,child)
	){
		node=(of_node){.fdt=dev->of.fdt,.node=child};
		if(of_is_enabled(&node))count++;
	}
	return count;
}

static int adc_keys_load_map(adc_keys*keys,fdt tree){
	of_node node;
	uint32_t threshold,code;
	unsigned i=0,j;
	int child,r;
	for(
		child=fdt_first_subnode(tree,keys->dev->of.node);child>=0;
		child=fdt_next_subnode(tree,child)
	){
		node=(of_node){.fdt=keys->dev->of.fdt,.node=child};
		if(!of_is_enabled(&node))continue;
		if((r=of_read_u32(&node,"press-threshold-microvolt",&threshold))!=0)return r;
		if((r=of_read_u32(&node,"linux,code",&code))!=0)return r;
		if(threshold>=keys->keyup_uv||code>KEY_MAX)return EINVAL;
		for(j=0;j<i;j++)if(keys->map[j].threshold_uv==threshold)return EINVAL;
		keys->map[i++]=(adc_key){.threshold_uv=threshold,.code=code};
	}
	return i==keys->count?0:EINVAL;
}

static int adc_keys_probe(device*dev){
	static bool policy_initialized;
	adc_keys*keys;
	task*worker=NULL;
	fdt tree;
	int count,r;
	if(unlikely(!dev||!(keys=dev->data)))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(&dev->of))))return ENODEV;
	keys->dev=dev;
	r=of_read_u32(
		&dev->of,
		"keyup-threshold-microvolt",
		&keys->keyup_uv
	);
	if(r||!keys->keyup_uv)return r?:EINVAL;
	if(of_read_u32(&dev->of,"poll-interval",&keys->poll_ms))keys->poll_ms=ADC_KEYS_DEFAULT_POLL_MS;
	else if(!keys->poll_ms)return EINVAL;
	keys->autorepeat=fdt_getprop(tree,dev->of.node,"autorepeat",NULL)!=NULL;
	count=adc_keys_count_children(dev,tree);
	if(count<=0)return count<0?-count:ENODEV;
	keys->count=(unsigned)count;
	if(unlikely(!(keys->map=zalloc(sizeof(*keys->map)*keys->count))))return ENOMEM;
	if((r=adc_keys_load_map(keys,tree))!=0)goto fail;
	keys->channel=sensor_channel_get(dev,"buttons");
	if(!keys->channel){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	memzero(&keys->input,sizeof(keys->input));
	keys->input.name="adc-keys";
	keys->input.phys="adc-keys/input0";
	keys->input.dev=dev;
	keys->input.driver_data=keys;
	keys->input.id.bustype=BUS_HOST;
	keys->input.id.vendor=1;
	keys->input.id.product=1;
	keys->input.id.version=0x100;
	keys->input.kind=INPUT_DEVICE_BUTTONS;
	for(unsigned i=0;i<keys->count;i++){
		r=input_set_capability(
			&keys->input,
			EV_KEY,
			keys->map[i].code
		);
		if(r)goto fail;
	}
	if(keys->autorepeat){
		if((r=input_set_capability(&keys->input,EV_REP,REP_DELAY))!=0)goto fail;
		if((r=input_set_capability(&keys->input,EV_REP,REP_PERIOD))!=0)goto fail;
		input_enable_softrepeat(&keys->input,ADC_KEYS_REPEAT_DELAY_MS,ADC_KEYS_REPEAT_PERIOD_MS);
	}
	if((r=input_register_device(&keys->input))!=0)goto fail;
	keys->input_registered=true;
	if(!policy_initialized){
		r=input_power_policy_init();
		if(r&&r!=EEXIST)goto fail_input;
		policy_initialized=true;
	}
	// joined when it stops, so not detached
	worker=task_create_kernel_ex("adc-keys",adc_keys_worker,keys,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!worker)){
		r=errno?:ENOMEM;
		goto fail_input;
	}
	keys->worker=worker;
	if((r=task_start(worker))!=0){
		keys->worker=NULL;
		task_free(worker);
		goto fail_input;
	}
	dev_info(
		dev,
		"registered %u ADC key%s, poll %u ms%s",
		keys->count,
		keys->count==1?"":"s",
		keys->poll_ms,
		keys->autorepeat?", autorepeat":""
	);
	return 0;
fail_input:
	(void)input_unregister_device(&keys->input);
	keys->input_registered=false;
fail:
	sensor_channel_put(keys->channel);
	keys->channel=NULL;
	free(keys->map);
	keys->map=NULL;
	return r;
}

static int adc_keys_remove(device*dev){
	adc_keys*keys=dev?dev->data:NULL;
	int r;
	if(!keys)return 0;
	if((r=adc_keys_stop(keys))!=0)return r;
	if(keys->input_registered){
		if((r=input_unregister_device(&keys->input))!=0)return r;
		keys->input_registered=false;
	}
	sensor_channel_put(keys->channel);
	keys->channel=NULL;
	free(keys->map);
	keys->map=NULL;
	keys->count=0;
	return 0;
}

static of_match adc_keys_matches[]={
	{"adc-keys",NULL},
	{NULL,NULL},
};

static driver adc_keys_driver={
	.id="adc-keys",
	.name="ADC resistor-ladder keys",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(adc_keys),
	.probe=adc_keys_probe,
	.remove=adc_keys_remove,
	.of=adc_keys_matches,
};
REGISTER_DRIVER(adc_keys_driver);

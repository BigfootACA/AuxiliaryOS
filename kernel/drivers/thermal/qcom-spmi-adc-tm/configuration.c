/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC ADC thermal monitor device-tree configuration. */

#include"qcom-spmi-adc-tm.h"
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

#define QCOM_ADC5_MAX_CHANNEL         0xc0U
#define QCOM_ADC7_MAX_VIRTUAL_CHANNEL 0x1000U
#define QCOM_ADC_TM_BTM_BASE          0x60U
#define QCOM_ADC_TM_BTM_STRIDE        8U
#define QCOM_ADC_TM_FAST_AVG_MAX      7U

const qcom_adc_tm_variant qcom_adc_tm5_variant={
	.generation=QCOM_ADC_TM5,
	.full_scale=0x70e4,
	.decimation={250,420,840},
	.settle={15,100,200,300,400,500,600,700,1000,2000,4000,8000,16000,32000,64000,128000},
	.settle_count=16,
};

const qcom_adc_tm_variant qcom_adc_tm_hc_variant={
	.generation=QCOM_ADC_TM_HC,
	.full_scale=0x70e4,
	.decimation={256,512,1024},
	.settle={0,100,200,300,400,500,600,700,1000,2000,4000,6000,8000,10000},
	.settle_count=14,
};

const qcom_adc_tm_variant qcom_adc_tm_hc_downstream_variant={
	.generation=QCOM_ADC_TM_HC,
	.full_scale=0x70e4,
	.decimation={256,512,1024},
	.settle={0,100,200,300,400,500,600,700,1000,2000,4000,6000,8000,10000},
	.settle_count=14,
	.downstream_binding=true,
};

const qcom_adc_tm_variant qcom_adc_tm5_gen2_variant={
	.generation=QCOM_ADC_TM5_GEN2,
	.full_scale=0x70e4,
	.decimation={85,340,1360},
	.settle={15,100,200,300,400,500,600,700,1000,2000,4000,8000,16000,32000,64000,128000},
	.settle_count=16,
};

static bool qcom_adc_tm_property_present(fdt tree,int node,const char*name){
	return fdt_getprop(tree,node,name,NULL)!=NULL;
}

static int qcom_adc_tm_decimation(const qcom_adc_tm_variant*variant,uint32_t value){
	for(unsigned i=0;i<ARRAY_SIZE(variant->decimation);i++)
		if(variant->decimation[i]==value)return (int)i;
	return -1;
}

static int qcom_adc_tm_settle(const qcom_adc_tm_variant*variant,uint32_t value){
	for(unsigned i=0;i<variant->settle_count;i++)if(variant->settle[i]==value)return (int)i;
	return -1;
}

static int qcom_adc_tm_prescale(uint32_t numerator,uint32_t denominator){
	static const uint16_t ratios[][2]={
		{1,1},
		{1,3},
		{1,4},
		{1,6},
		{1,20},
		{1,8},
		{10,81},
		{1,10},
		{1,16},
	};
	for(unsigned i=0;i<ARRAY_SIZE(ratios);i++)
		if(ratios[i][0]==numerator&&ratios[i][1]==denominator)return (int)i;
	return -1;
}

static int qcom_adc_tm_parse_downstream_channel(
	qcom_spmi_adc_tm*tm,fdt tree,int node,qcom_adc_tm_channel*channel
){
	const char*calibration;
	uint32_t adc_channel,btm_channel,value;
	int len;
	if(
		fdt_getprop_u32(tree,node,"reg",0,&adc_channel)<0||adc_channel>=QCOM_ADC5_MAX_CHANNEL||
		fdt_getprop_u32(tree,node,"qcom,btm-channel-number",0,&btm_channel)<0||btm_channel<QCOM_ADC_TM_BTM_BASE||
		(btm_channel-QCOM_ADC_TM_BTM_BASE)%QCOM_ADC_TM_BTM_STRIDE!=0
	)return EINVAL;
	btm_channel=(btm_channel-QCOM_ADC_TM_BTM_BASE)/QCOM_ADC_TM_BTM_STRIDE;
	if(btm_channel>=QCOM_ADC_TM_NUM_CHANNELS)return EINVAL;
	channel->tm=tm;
	channel->channel=btm_channel;
	channel->adc_channel=adc_channel;
	channel->consumer.of=tm->dev->of;
	spinlock_init(&channel->consumer.lock);
	spinlock_init(&channel->consumer.tx_lock);
	channel->prescale=0;
	channel->settle=0;
	channel->calibration=2;
	channel->decimation=tm->decimation;
	channel->average=tm->average;
	if(fdt_getprop_u32(tree,node,"qcom,pre-div-channel-scaling",0,&value)<0||value>=9U)return EINVAL;
	channel->prescale=(uint8_t)value;
	if(fdt_getprop_u32(tree,node,"qcom,hw-settle-time",0,&value)<0||value>=tm->variant->settle_count)return EINVAL;
	channel->settle=(uint8_t)value;
	calibration=fdt_getprop(tree,node,"qcom,calibration-type",&len);
	if(!calibration||len<=0||!memchr(calibration,0,(size_t)len))return EINVAL;
	if(!strcmp(calibration,"ratiometric"))channel->calibration=1;
	else if(strcmp(calibration,"absolute"))return EINVAL;
	channel->adc=sensor_channel_get_prop(&channel->consumer,"qcom,adc_tm-vadc",channel->adc_channel);
	if(!channel->adc)return errno?:EPROBE_DEFER;
	return 0;
}

static int qcom_adc_tm_parse_channel(qcom_spmi_adc_tm*tm,fdt tree,int node,qcom_adc_tm_channel*channel){
	of_phandle_args args;
	uint32_t value;
	uint32_t numerator;
	uint32_t denominator;
	int index;
	int r;
	if(tm->variant->downstream_binding)return qcom_adc_tm_parse_downstream_channel(tm,tree,node,channel);
	if(fdt_getprop_u32(tree,node,"reg",0,&value)<0||value>=QCOM_ADC_TM_NUM_CHANNELS)return EINVAL;
	channel->tm=tm;
	channel->channel=value;
	channel->consumer.of=(of_node){.fdt=tm->dev->of.fdt,.node=node};
	spinlock_init(&channel->consumer.lock);
	spinlock_init(&channel->consumer.tx_lock);
	if((r=of_parse_phandle_with_fixed_args(&channel->consumer.of,"io-channels",1,0,&args))!=0)return r;
	if(args.args_count!=1)return EINVAL;
	channel->adc_channel=args.args[0];
	if(tm->variant->generation==QCOM_ADC_TM5_GEN2){
		if(channel->adc_channel>=QCOM_ADC7_MAX_VIRTUAL_CHANNEL||(channel->adc_channel&0xffU)>=QCOM_ADC5_MAX_CHANNEL)return EINVAL;
	}else if(channel->adc_channel>=QCOM_ADC5_MAX_CHANNEL)return EINVAL;
	channel->prescale=0;
	channel->settle=0;
	channel->calibration=2;
	channel->decimation=2;
	channel->average=0;
	if(qcom_adc_tm_property_present(tree,node,"qcom,ratiometric"))channel->calibration=1;
	if(fdt_getprop_u32(tree,node,"qcom,pre-scaling",0,&numerator)>=0){
		if(fdt_getprop_u32(tree,node,"qcom,pre-scaling",1,&denominator)<0)return EINVAL;
		if((index=qcom_adc_tm_prescale(numerator,denominator))<0)return EINVAL;
		channel->prescale=(uint8_t)index;
	}
	if(fdt_getprop_u32(tree,node,"qcom,hw-settle-time-us",0,&value)>=0){
		if((index=qcom_adc_tm_settle(tm->variant,value))<0)return EINVAL;
		channel->settle=(uint8_t)index;
	}
	if(tm->variant->generation==QCOM_ADC_TM5_GEN2){
		if(fdt_getprop_u32(tree,node,"qcom,decimation",0,&value)>=0){
			if((index=qcom_adc_tm_decimation(tm->variant,value))<0)return EINVAL;
			channel->decimation=(uint8_t)index;
		}
		if(fdt_getprop_u32(tree,node,"qcom,avg-samples",0,&value)>=0){
			if(!value||value>16U||(value&(value-1U)))return EINVAL;
			channel->average=(uint8_t)__builtin_ctz(value);
		}
	}
	channel->adc=sensor_channel_get_index(&channel->consumer,0);
	if(!channel->adc)return errno?:EPROBE_DEFER;
	return 0;
}

int qcom_adc_tm_parse(qcom_spmi_adc_tm*tm){
	fdt tree=device_get_fdt(tm->dev);
	uint32_t value;
	unsigned count=0;
	unsigned index=0;
	int entry;
	int node;
	int r;
	if(!tree)return ENODEV;
	tm->decimation=2;
	tm->average=0;
	if(tm->variant->downstream_binding){
		if(fdt_getprop_u32(tree,tm->dev->of.node,"qcom,decimation",0,&value)<0||value>=ARRAY_SIZE(tm->variant->decimation))return EINVAL;
		tm->decimation=(uint8_t)value;
		if(fdt_getprop_u32(tree,tm->dev->of.node,"qcom,fast-avg-setup",0,&value)<0||value>QCOM_ADC_TM_FAST_AVG_MAX)return EINVAL;
		tm->average=(uint8_t)value;
	}else if(fdt_getprop_u32(tree,tm->dev->of.node,"qcom,decimation",0,&value)>=0){
		if((entry=qcom_adc_tm_decimation(tm->variant,value))<0)return EINVAL;
		tm->decimation=(uint8_t)entry;
	}
	if(!tm->variant->downstream_binding&&fdt_getprop_u32(tree,tm->dev->of.node,"qcom,avg-samples",0,&value)>=0){
		if(!value||value>16U||(value&(value-1U)))return EINVAL;
		tm->average=(uint8_t)__builtin_ctz(value);
	}
	fdt_for_each_subnode(node,tree,tm->dev->of.node)if(fdt_is_enabled(tree,node))count++;
	if(!count||count>QCOM_ADC_TM_NUM_CHANNELS)return EINVAL;
	tm->channel=zalloc(sizeof(*tm->channel)*count);
	if(!tm->channel)return ENOMEM;
	fdt_for_each_subnode(node,tree,tm->dev->of.node){
		if(!fdt_is_enabled(tree,node))continue;
		if((r=qcom_adc_tm_parse_channel(tm,tree,node,&tm->channel[index]))!=0)return r;
		tm->channel_count=index+1U;
		for(unsigned i=0;i<index;i++)if(tm->channel[i].channel==tm->channel[index].channel)return EEXIST;
		index++;
	}
	return 0;
}

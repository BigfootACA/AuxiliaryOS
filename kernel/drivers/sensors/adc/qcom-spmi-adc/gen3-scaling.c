/* SPDX-License-Identifier: GPL-2.0-only */
/* ADC5 gen3 scaling from Linux downstream qcom-vadc-common.c. */
#include"qcom-spmi-adc.h"

static const qcom_adc_map_point die_temp_lite[]={
	{833200,-60000},{798300,-40000},{762900,-20000},{727100,0},
	{690900,20000},{654400,40000},{617500,60000},{580400,80000},
	{543000,100000},{505400,120000},{467600,140000},{429600,160000},
};

int qcom_adc_gen3_scale_result(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t code,int*value){
	const qcom_adc_prescale*ratio;
	int64_t result;
	int voltage;
	if(!adc||!channel||!value||channel->prescale>=QCOM_ADC_PRESCALE_COUNT)return EINVAL;
	if(channel->scale==QCOM_ADC_SCALE_CURRENT_RAW){
		ratio=&qcom_adc_prescales[channel->prescale];
		if(!ratio->numerator)return EINVAL;
		result=(int64_t)(int16_t)code*ratio->denominator/ratio->numerator;
	}else{
		voltage=qcom_adc_scale_code(adc,channel,code,1);
		if(channel->scale==QCOM_ADC_SCALE_DIE_TEMP_LITE)
			return qcom_adc_map(die_temp_lite,ARRAY_SIZE(die_temp_lite),voltage,value);
		if(channel->scale!=QCOM_ADC_SCALE_SMB_TEMP_PM7)return EINVAL;
		result=((int64_t)25000*voltage-INT64_C(24885000000))*10000/INT64_C(894000000)+25000;
		if(result<0)result=0;
	}
	*value=result>INT_MAX?INT_MAX:result<INT_MIN?INT_MIN:(int)result;
	return 0;
}

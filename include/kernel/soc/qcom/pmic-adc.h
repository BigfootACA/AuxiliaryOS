/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_QCOM_PMIC_ADC_H
#define _KERNEL_QCOM_PMIC_ADC_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef struct device device;

extern uint16_t qcom_adc_tm5_temp_volt_scale(
	unsigned prescale,uint32_t full_scale_code,int temperature
);
extern uint16_t qcom_adc_tm5_gen2_temp_res_scale(int temperature);
extern uint16_t qcom_adc_tm_temp_res_scale(int temperature,uint32_t raw_max);

#endif

#define QCOM_PMIC_ADC_GEN3_MAX_SDAMS 2U

typedef struct qcom_pmic_adc_tm_ops{
	void*ctx;
	unsigned sdam_count;
	unsigned irq_sdam[QCOM_PMIC_ADC_GEN3_MAX_SDAMS];
	int(*read)(void*ctx,unsigned sdam,unsigned offset,void*data,size_t length);
	int(*write)(void*ctx,unsigned sdam,unsigned offset,const void*data,size_t length);
	int(*lock)(void*ctx);
	void(*unlock)(void*ctx);
	int(*read_processed)(void*ctx,unsigned virtual_channel,int*value);
}qcom_pmic_adc_tm_ops;

typedef struct qcom_pmic_adc_tm_channel{
	unsigned virtual_channel;
	uint8_t sid;
	uint8_t channel;
	uint8_t calibration;
	uint8_t decimation;
	uint8_t average;
	uint8_t settle;
	uint32_t raw_max;
	bool read_only;
}qcom_pmic_adc_tm_channel;

extern void*qcom_pmic_adc_tm_register(
	device*dev,const qcom_pmic_adc_tm_ops*ops,
	const qcom_pmic_adc_tm_channel*channels,unsigned count
);
extern int qcom_pmic_adc_tm_irq(void*tm,unsigned sdam);
extern int qcom_pmic_adc_tm_get_temp(void*tm,unsigned channel,int*value);
extern int qcom_pmic_adc_tm_set_trips(void*tm,unsigned channel,int low,int high);
extern int qcom_pmic_adc_tm_remove(void*tm);

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_QCOM_PMIC_ADC_H
#define _KERNEL_QCOM_PMIC_ADC_H

#include<defines.h>
#include<stdint.h>

extern uint16_t qcom_adc_tm5_temp_volt_scale(
	unsigned prescale,uint32_t full_scale_code,int temperature
);
extern uint16_t qcom_adc_tm5_gen2_temp_res_scale(int temperature);

#endif

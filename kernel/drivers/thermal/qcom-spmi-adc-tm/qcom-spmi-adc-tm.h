/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_THERMAL_QCOM_SPMI_ADC_TM_H
#define KERNEL_DRIVERS_THERMAL_QCOM_SPMI_ADC_TM_H

#include<defines.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/soc/spmi.h>
#include<kernel/sensors/sensor.h>
#include<kernel/sensors/thermal.h>

#define QCOM_ADC_TM_NUM_CHANNELS 8U

typedef enum qcom_adc_tm_generation{
	QCOM_ADC_TM5,
	QCOM_ADC_TM_HC,
	QCOM_ADC_TM5_GEN2,
}qcom_adc_tm_generation;

typedef struct qcom_adc_tm_variant{
	qcom_adc_tm_generation generation;
	uint16_t full_scale;
	uint16_t decimation[3];
	uint32_t settle[16];
	uint8_t settle_count;
	bool downstream_binding;
}qcom_adc_tm_variant;

typedef struct qcom_spmi_adc_tm qcom_spmi_adc_tm;

typedef struct qcom_adc_tm_channel{
	qcom_spmi_adc_tm*tm;
	unsigned channel;
	unsigned adc_channel;
	uint8_t prescale;
	uint8_t settle;
	uint8_t decimation;
	uint8_t average;
	uint8_t calibration;
	bool measurement_enabled;
	bool low_threshold_enabled;
	device consumer;
	struct sensor_channel*adc;
}qcom_adc_tm_channel;

struct qcom_spmi_adc_tm{
	device*dev;
	spmi_device spmi;
	const qcom_adc_tm_variant*variant;
	uint16_t base;
	uint8_t decimation;
	uint8_t average;
	qcom_adc_tm_channel*channel;
	unsigned channel_count;
	mutex lock;
	unsigned irq;
	bool irq_registered;
	thermal_device thermal;
};

extern const qcom_adc_tm_variant qcom_adc_tm5_variant;
extern const qcom_adc_tm_variant qcom_adc_tm_hc_variant;
extern const qcom_adc_tm_variant qcom_adc_tm_hc_downstream_variant;
extern const qcom_adc_tm_variant qcom_adc_tm5_gen2_variant;
extern int qcom_adc_tm_parse(qcom_spmi_adc_tm*tm);
extern int qcom_adc_tm_init(qcom_spmi_adc_tm*tm);
extern bool qcom_adc_tm_irq(unsigned irq,void*arg);
extern int qcom_adc_tm_cleanup(qcom_spmi_adc_tm*tm);
extern const thermal_ops qcom_adc_tm_ops;
extern void qcom_pmic_adc_tm_test_set_notify(
	void*data,void(*notify)(void*,unsigned),void*context
);

#endif

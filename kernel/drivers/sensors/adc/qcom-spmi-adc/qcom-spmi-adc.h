/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SENSORS_ADC_QCOM_SPMI_ADC_H
#define KERNEL_DRIVERS_SENSORS_ADC_QCOM_SPMI_ADC_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/spmi.h>
#include<kernel/sensors/sensor.h>
#include<kernel/soc/qcom/pmic-adc.h>

#define ADC5_USR_REVISION1              0x00U
#define ADC5_USR_STATUS1                0x08U
#define ADC5_USR_STATUS1_CONV_FAULT     BIT(7)
#define ADC5_USR_STATUS1_EOC            BIT(0)
#define ADC5_USR_STATUS1_REQ_EOC_MASK   0x03U
#define ADC5_USR_DIG_PARAM              0x42U
#define ADC5_DIG_CAL_VAL                BIT(6)
#define ADC5_DIG_CAL_SEL                0x30U
#define ADC5_DIG_DEC_RATIO              0x0cU
#define ADC5_USR_FAST_AVG_CTL           0x43U
#define ADC5_FAST_AVG_SAMPLES           0x07U
#define ADC5_USR_CH_SEL_CTL             0x44U
#define ADC5_USR_DELAY_CTL              0x45U
#define ADC5_HW_SETTLE_DELAY            0x0fU
#define ADC5_USR_EN_CTL1                0x46U
#define ADC5_USR_EN                     BIT(7)
#define ADC5_USR_CONV_REQ               0x47U
#define ADC5_CONV_REQ                   BIT(7)
#define ADC5_USR_DATA0                  0x50U
#define ADC5_APP_SID                    0x40U
#define ADC5_APP_SID_MASK               0x0fU
#define ADC5_DATA_INVALID               0x8000U
#define ADC5_MAX_CHANNEL                0xc0U
#define ADC7_MAX_VIRTUAL_CHANNEL        0x1000U
#define ADC5_MAX_CONFIGURED_CHANNELS    256U
#define ADC5_POLL_RETRIES               100U
#define ADC5_POLL_DELAY_MS              1U
#define ADC5_FULL_SCALE                 0x70e4U
#define ADC5_REV2_FULL_SCALE            0x4000U
#define ADC5_CURRENT_FULL_SCALE         0x2710U
#define ADC5_REV2_CURRENT_FULL_SCALE    0x1800U
#define ADC5_GEN3_CURRENT_FULL_SCALE    0x2ee0U
#define ADC5_GEN4_CURRENT_FULL_SCALE    0x4e20U
#define ADC5_GEN4_RATIO_MAX             0xffffU
#define ADC5_MAX_CODE                   0x7fffU
#define ADC7_RATIO_MAX                  BIT(14)
#define ADC_PULLUP_OHMS                 100000

#define ADC5_GEN3_MAX_SDAMS             2U
#define ADC5_GEN3_HS                    0x45U
#define ADC5_GEN3_HS_READY              BIT(0)
#define ADC5_GEN3_STATUS1               0x46U
#define ADC5_GEN3_STATUS1_CONV_FAULT    BIT(7)
#define ADC5_GEN3_EOC_STS               0x4aU
#define ADC5_GEN3_EOC_CHAN_0            BIT(0)
#define ADC5_GEN3_EOC_CLR               0x4bU
#define ADC5_GEN3_CONV_ERR_CLR          0x4eU
#define ADC5_GEN3_CONV_ERR_CLR_REQ      BIT(0)
#define ADC5_GEN3_SID                   0x4fU
#define ADC5_GEN3_SID_MASK              0x0fU
#define ADC5_GEN3_PERPH_CH              0x50U
#define ADC5_GEN3_CHAN_CONV_REQ         BIT(7)
#define ADC5_GEN3_TIMER_SEL             0x51U
#define ADC5_GEN3_TIME_IMMEDIATE        0x01U
#define ADC5_GEN3_DIG_PARAM             0x52U
#define ADC5_GEN3_DIG_PARAM_CAL_MASK    0x30U
#define ADC5_GEN3_DIG_PARAM_DEC_MASK    0x0cU
#define ADC5_GEN3_FAST_AVG              0x53U
#define ADC5_GEN3_FAST_AVG_ENABLE       BIT(7)
#define ADC5_GEN3_FAST_AVG_MASK         0x07U
#define ADC5_GEN3_CH_SEL                0x54U
#define ADC5_GEN3_DELAY_CTL             0x55U
#define ADC5_GEN3_SETTLE_MASK           0x0fU
#define ADC5_GEN3_CH_DATA0              0x5cU
#define ADC5_GEN3_CONV_REQ              0xe5U
#define ADC5_GEN3_CONV_REQ_REQUEST      BIT(0)
#define ADC5_GEN3_CONFIG_REGS           7U
#define ADC5_GEN3_HS_RETRIES            150U
#define ADC5_GEN3_HS_DELAY_MS           1U
#define ADC5_GEN3_CONV_TIMEOUT_MS       501U
#define QCOM_ADC_GEN3_COMPLETION_GENERATION 1
#define QCOM_ADC_RETRY_MIN_MS           1000U
#define QCOM_ADC_RETRY_MAX_MS           30000U
#define QCOM_ADC_TIMEOUT_WARN_MS        10000U
#define QCOM_ADC_PRESCALE_COUNT         19U

typedef struct qcom_adc_map_point{
	int32_t x;
	int32_t y;
}qcom_adc_map_point;

typedef struct qcom_adc_prescale{
	uint32_t numerator;
	uint32_t denominator;
}qcom_adc_prescale;

typedef enum qcom_adc_generation{
	QCOM_ADC5,
	QCOM_ADC7,
	QCOM_ADC5_REV2,
	QCOM_ADC5_GEN3,
}qcom_adc_generation;

typedef enum qcom_adc_scale{
	QCOM_ADC_SCALE_VOLTAGE,
	QCOM_ADC_SCALE_THERM_100K,
	QCOM_ADC_SCALE_THERM_100K_ADC7,
	QCOM_ADC_SCALE_DIE_TEMP,
	QCOM_ADC_SCALE_DIE_TEMP_ADC7,
	QCOM_ADC_SCALE_CHG_TEMP,
	QCOM_ADC_SCALE_SMB_TEMP,
	QCOM_ADC_SCALE_CHG_TEMP_PM7,
	QCOM_ADC_SCALE_CURRENT,
	QCOM_ADC_SCALE_MILLIVOLT,
	QCOM_ADC_SCALE_DIE_TEMP_LITE,
	QCOM_ADC_SCALE_SMB_TEMP_PM7,
	QCOM_ADC_SCALE_CURRENT_RAW,
}qcom_adc_scale;

typedef struct qcom_adc_variant{
	qcom_adc_generation generation;
	uint16_t full_scale;
	uint16_t full_scale_cur;
	uint16_t raw_max;
	uint16_t decimation[3];
	uint32_t settle1[16];
	uint32_t settle2[16];
	bool downstream_enums;
}qcom_adc_variant;

typedef struct qcom_adc_channel{
	unsigned virtual_channel;
	uint8_t channel;
	uint8_t sid;
	uint8_t decimation;
	uint8_t prescale;
	uint8_t settle;
	uint8_t average;
	uint8_t calibration;
	uint8_t calibration_value;
	uint16_t full_scale_cur;
	uint16_t raw_max;
	qcom_adc_scale scale;
	const char*label;
	bool tm;
	bool tm_iio;
}qcom_adc_channel;

typedef struct qcom_spmi_adc{
	device*dev;
	spmi_device spmi;
	const qcom_adc_variant*variant;
	uint16_t base[ADC5_GEN3_MAX_SDAMS];
	unsigned base_count;
	qcom_adc_channel*channel;
	unsigned channel_count;
	mutex lock;
	completion complete;
	unsigned irq;
	unsigned irq_sdam[ADC5_GEN3_MAX_SDAMS];
	unsigned irq_count,eoc_count;
	uint64_t timeout_warn_at;
	uint64_t retry_at;
	uint64_t conversion_generation;
	uint64_t completed_generation;
	unsigned failure_count;
	bool irq_registered;
	bool irq_sdam_registered[ADC5_GEN3_MAX_SDAMS];
	void*tm;
	struct sensor_device sensor;
	struct sensor_channel_spec*sensor_channels;
}qcom_spmi_adc;

extern const qcom_adc_prescale qcom_adc_prescales[QCOM_ADC_PRESCALE_COUNT];
extern const qcom_adc_variant adc5_variant;
extern const qcom_adc_variant adc7_variant;
extern const qcom_adc_variant adc5_rev2_variant;
extern const qcom_adc_variant adc5_gen3_variant;
extern const qcom_adc_variant qpnp_vadc_hc_variant;
extern int qcom_adc_get_type(qcom_spmi_adc*adc,unsigned channel,enum sensor_type*type);
extern int qcom_adc_read_sdam(qcom_spmi_adc*adc,unsigned sdam,unsigned offset,void*data,size_t length);
extern int qcom_adc_write_sdam(qcom_spmi_adc*adc,unsigned sdam,unsigned offset,const void*data,size_t length);
extern int qcom_adc_read(qcom_spmi_adc*adc,unsigned offset,void*data,size_t length);
extern int qcom_adc_write(qcom_spmi_adc*adc,unsigned offset,const void*data,size_t length);
extern int qcom_adc_update(qcom_spmi_adc*adc,unsigned offset,uint8_t mask,uint8_t value);
extern int qcom_adc_map(const qcom_adc_map_point*points,unsigned count,int32_t input,int*output);
extern int qcom_adc_scale_code(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t code,unsigned factor);
extern int qcom_adc_gen3_scale_result(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t code,int*value);
extern int32_t qcom_adc_map_inverse(const qcom_adc_map_point*points,unsigned count,int input);
extern qcom_adc_channel*qcom_adc_find_channel(qcom_spmi_adc*adc,unsigned virtual_channel);
extern int qcom_adc_parse_channels(qcom_spmi_adc*adc);
extern int qcom_adc_scale_result(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t code,int*value);
extern int qcom_adc_convert(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t*result);
extern int qcom_adc_probe(device*dev);
extern int qcom_adc_remove(device*dev);
extern int qcom_adc_gen3_wait_handshake(qcom_spmi_adc*adc);
extern int qcom_adc_gen3_status_clear(qcom_spmi_adc*adc,unsigned offset,uint8_t value);
extern int qcom_adc_gen3_configure(qcom_spmi_adc*adc,qcom_adc_channel*channel);
extern int qcom_adc_gen3_convert(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t*result);
extern int qcom_adc_read_raw(qcom_spmi_adc *adc, unsigned int channel,
				     uint32_t *value);

#endif

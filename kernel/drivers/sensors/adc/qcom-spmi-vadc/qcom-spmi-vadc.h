/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SENSORS_ADC_QCOM_SPMI_VADC_H
#define KERNEL_DRIVERS_SENSORS_ADC_QCOM_SPMI_VADC_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/task/sync.h>
#include<kernel/soc/spmi.h>
#include<kernel/sensors/sensor.h>

/* Channel numbers, from dt-bindings/iio/qcom,spmi-vadc.h. */
#define VADC_USBIN                             0x00U
#define VADC_DCIN                              0x01U
#define VADC_VCHG_SNS                          0x02U
#define VADC_SPARE1_03                         0x03U
#define VADC_USB_ID_MV                         0x04U
#define VADC_VCOIN                             0x05U
#define VADC_VBAT_SNS                          0x06U
#define VADC_VSYS                              0x07U
#define VADC_DIE_TEMP                          0x08U
#define VADC_REF_625MV                         0x09U
#define VADC_REF_1250MV                        0x0aU
#define VADC_CHG_TEMP                          0x0bU
#define VADC_SPARE1                            0x0cU
#define VADC_SPARE2                            0x0dU
#define VADC_GND_REF                           0x0eU
#define VADC_VDD_VADC                          0x0fU

#define VADC_P_MUX1_1_1                        0x10U
#define VADC_P_MUX2_1_1                        0x11U
#define VADC_P_MUX3_1_1                        0x12U
#define VADC_P_MUX4_1_1                        0x13U
#define VADC_P_MUX5_1_1                        0x14U
#define VADC_P_MUX6_1_1                        0x15U
#define VADC_P_MUX7_1_1                        0x16U
#define VADC_P_MUX8_1_1                        0x17U
#define VADC_P_MUX9_1_1                        0x18U
#define VADC_P_MUX10_1_1                       0x19U
#define VADC_P_MUX11_1_1                       0x1aU
#define VADC_P_MUX12_1_1                       0x1bU
#define VADC_P_MUX13_1_1                       0x1cU
#define VADC_P_MUX14_1_1                       0x1dU
#define VADC_P_MUX15_1_1                       0x1eU
#define VADC_P_MUX16_1_1                       0x1fU

#define VADC_P_MUX1_1_3                        0x20U
#define VADC_P_MUX2_1_3                        0x21U
#define VADC_P_MUX3_1_3                        0x22U
#define VADC_P_MUX4_1_3                        0x23U
#define VADC_P_MUX5_1_3                        0x24U
#define VADC_P_MUX6_1_3                        0x25U
#define VADC_P_MUX7_1_3                        0x26U
#define VADC_P_MUX8_1_3                        0x27U
#define VADC_P_MUX9_1_3                        0x28U
#define VADC_P_MUX10_1_3                       0x29U
#define VADC_P_MUX11_1_3                       0x2aU
#define VADC_P_MUX12_1_3                       0x2bU
#define VADC_P_MUX13_1_3                       0x2cU
#define VADC_P_MUX14_1_3                       0x2dU
#define VADC_P_MUX15_1_3                       0x2eU
#define VADC_P_MUX16_1_3                       0x2fU

#define VADC_LR_MUX1_BAT_THERM                 0x30U
#define VADC_LR_MUX2_BAT_ID                    0x31U
#define VADC_LR_MUX3_XO_THERM                  0x32U
#define VADC_LR_MUX4_AMUX_THM1                 0x33U
#define VADC_LR_MUX5_AMUX_THM2                 0x34U
#define VADC_LR_MUX6_AMUX_THM3                 0x35U
#define VADC_LR_MUX7_HW_ID                     0x36U
#define VADC_LR_MUX8_AMUX_THM4                 0x37U
#define VADC_LR_MUX9_AMUX_THM5                 0x38U
#define VADC_LR_MUX10_USB_ID                   0x39U
#define VADC_AMUX_PU1                          0x3aU
#define VADC_AMUX_PU2                          0x3bU
#define VADC_LR_MUX3_BUF_XO_THERM               0x3cU

#define VADC_LR_MUX1_PU1_BAT_THERM             0x70U
#define VADC_LR_MUX2_PU1_BAT_ID                0x71U
#define VADC_LR_MUX3_PU1_XO_THERM              0x72U
#define VADC_LR_MUX4_PU1_AMUX_THM1             0x73U
#define VADC_LR_MUX5_PU1_AMUX_THM2             0x74U
#define VADC_LR_MUX6_PU1_AMUX_THM3             0x75U
#define VADC_LR_MUX7_PU1_AMUX_HW_ID            0x76U
#define VADC_LR_MUX8_PU1_AMUX_THM4             0x77U
#define VADC_LR_MUX9_PU1_AMUX_THM5             0x78U
#define VADC_LR_MUX10_PU1_AMUX_USB_ID          0x79U
#define VADC_LR_MUX3_BUF_PU1_XO_THERM          0x7cU

#define VADC_LR_MUX1_PU2_BAT_THERM             0xb0U
#define VADC_LR_MUX2_PU2_BAT_ID                0xb1U
#define VADC_LR_MUX3_PU2_XO_THERM              0xb2U
#define VADC_LR_MUX4_PU2_AMUX_THM1             0xb3U
#define VADC_LR_MUX5_PU2_AMUX_THM2             0xb4U
#define VADC_LR_MUX6_PU2_AMUX_THM3             0xb5U
#define VADC_LR_MUX7_PU2_AMUX_HW_ID            0xb6U
#define VADC_LR_MUX8_PU2_AMUX_THM4             0xb7U
#define VADC_LR_MUX9_PU2_AMUX_THM5             0xb8U
#define VADC_LR_MUX10_PU2_AMUX_USB_ID          0xb9U
#define VADC_LR_MUX3_BUF_PU2_XO_THERM          0xbcU

#define VADC_LR_MUX1_PU1_PU2_BAT_THERM         0xf0U
#define VADC_LR_MUX2_PU1_PU2_BAT_ID            0xf1U
#define VADC_LR_MUX3_PU1_PU2_XO_THERM          0xf2U
#define VADC_LR_MUX4_PU1_PU2_AMUX_THM1         0xf3U
#define VADC_LR_MUX5_PU1_PU2_AMUX_THM2         0xf4U
#define VADC_LR_MUX6_PU1_PU2_AMUX_THM3         0xf5U
#define VADC_LR_MUX7_PU1_PU2_AMUX_HW_ID        0xf6U
#define VADC_LR_MUX8_PU1_PU2_AMUX_THM4         0xf7U
#define VADC_LR_MUX9_PU1_PU2_AMUX_THM5         0xf8U
#define VADC_LR_MUX10_PU1_PU2_AMUX_USB_ID      0xf9U
#define VADC_LR_MUX3_BUF_PU1_PU2_XO_THERM      0xfcU

#define VADC_CHAN_MIN                          VADC_USBIN
#define VADC_CHAN_MAX                          VADC_LR_MUX3_BUF_PU1_PU2_XO_THERM
#define VADC_REVISION2                         0x01U
#define VADC_REVISION2_SUPPORTED_VADC          1U
#define VADC_PERPH_TYPE                        0x04U
#define VADC_PERPH_TYPE_ADC                    8U
#define VADC_PERPH_SUBTYPE                     0x05U
#define VADC_PERPH_SUBTYPE_VADC                1U
#define VADC_STATUS1                           0x08U
#define VADC_STATUS1_OP_MODE                   4U
#define VADC_STATUS1_REQ_STS                   BIT(1)
#define VADC_STATUS1_EOC                       BIT(0)
#define VADC_STATUS1_REQ_STS_EOC_MASK          0x03U
#define VADC_MODE_CTL                          0x40U
#define VADC_OP_MODE_SHIFT                     3U
#define VADC_OP_MODE_NORMAL                    0U
#define VADC_AMUX_TRIM_EN                      BIT(1)
#define VADC_ADC_TRIM_EN                       BIT(0)
#define VADC_EN_CTL1                           0x46U
#define VADC_EN_CTL1_SET                       BIT(7)
#define VADC_ADC_CH_SEL_CTL                    0x48U
#define VADC_ADC_DIG_PARAM                     0x50U
#define VADC_ADC_DIG_DEC_RATIO_SEL_SHIFT       2U
#define VADC_HW_SETTLE_DELAY                   0x51U
#define VADC_CONV_REQ                          0x52U
#define VADC_CONV_REQ_SET                      BIT(7)
#define VADC_FAST_AVG_CTL                      0x5aU
#define VADC_FAST_AVG_EN                       0x5bU
#define VADC_FAST_AVG_EN_SET                   BIT(7)
#define VADC_ACCESS                            0xd0U
#define VADC_ACCESS_DATA                       0xa5U
#define VADC_PERH_RESET_CTL3                   0xdaU
#define VADC_FOLLOW_WARM_RB                    BIT(2)
#define VADC_DATA                              0x60U
#define VADC_CONV_TIME_MIN_US                  2000U
#define VADC_CONV_TIME_MAX_US                  2100U
#define VADC_MIN_ADC_CODE                      0x6000U
#define VADC_MAX_ADC_CODE                      0xa800U
#define VADC_ABSOLUTE_RANGE_UV                 625000
#define VADC_RATIOMETRIC_RANGE                 1800
#define VADC_DECIMATION_MIN                    512U
#define VADC_DECIMATION_MAX                    4096U
#define VADC_HW_SETTLE_DELAY_MAX               10000U
#define VADC_HW_SETTLE_SAMPLES_MAX             16U
#define VADC_AVG_SAMPLES_MAX                   512U
#define VADC_PRESCALE_COUNT                    8U

typedef enum qcom_vadc_calibration{
	QCOM_VADC_ABSOLUTE,
	QCOM_VADC_RATIOMETRIC,
}qcom_vadc_calibration;

typedef enum qcom_vadc_scale_fn{
	VADC_SCALE_NONE=-1,
	VADC_SCALE_DEFAULT=0,
	VADC_SCALE_THERM_100K,
	VADC_SCALE_PMIC_THERM,
	VADC_SCALE_XOTHERM,
	VADC_SCALE_PMI_CHG_TEMP,
}qcom_vadc_scale_fn;

typedef struct qcom_vadc_prescale{
	uint32_t numerator;
	uint32_t denominator;
}qcom_vadc_prescale;

typedef struct qcom_vadc_map_point{
	int32_t x;
	int32_t y;
}qcom_vadc_map_point;

typedef struct qcom_vadc_linear_graph{
	int32_t dy;
	int32_t dx;
	int32_t gnd;
}qcom_vadc_linear_graph;

typedef struct qcom_vadc_channel_info{
	const char*name;
	uint8_t prescale;
	enum sensor_type type;
	int16_t scale;
}qcom_vadc_channel_info;

typedef struct qcom_vadc_channel{
	unsigned channel;
	const char*name;
	uint8_t decimation;
	uint8_t prescale;
	uint8_t hw_settle_time;
	uint8_t avg_samples;
	int16_t scale;
	qcom_vadc_calibration calibration;
	enum sensor_type type;
}qcom_vadc_channel;

typedef struct qcom_spmi_vadc{
	device*dev;
	spmi_device spmi;
	uint16_t base;
	qcom_vadc_channel*channels;
	unsigned channel_count;
	mutex lock;
	completion complete;
	qcom_vadc_linear_graph graph[2];
	unsigned irq;
	bool irq_registered;
	bool poll_eoc;
	struct sensor_device sensor;
	struct sensor_channel_spec*sensor_channels;
}qcom_spmi_vadc;

extern const qcom_vadc_prescale qcom_vadc_prescales[VADC_PRESCALE_COUNT];
extern const qcom_vadc_channel_info qcom_vadc_channels[VADC_CHAN_MAX+1U];
extern int qcom_vadc_read(qcom_spmi_vadc*adc,uint16_t offset,uint8_t*data);
extern int qcom_vadc_write(qcom_spmi_vadc*adc,uint16_t offset,uint8_t data);
extern int qcom_vadc_reset(qcom_spmi_vadc*adc);
extern int qcom_vadc_check_revision(qcom_spmi_vadc*adc);
extern int qcom_vadc_parse_channels(qcom_spmi_vadc*adc);
extern qcom_vadc_channel*qcom_vadc_find_channel(qcom_spmi_vadc*adc,unsigned channel);
extern int qcom_vadc_measure_ref(qcom_spmi_vadc*adc);
extern int qcom_vadc_convert(qcom_spmi_vadc*adc,qcom_vadc_channel*channel,uint16_t*result);
extern int qcom_vadc_scale(const qcom_spmi_vadc*adc,const qcom_vadc_channel*channel,uint16_t code,int*value);
extern int qcom_vadc_prescaling_from_dt(uint32_t numerator,uint32_t denominator);
extern int qcom_vadc_hw_settle_from_dt(uint32_t value);
extern int qcom_vadc_avg_samples_from_dt(uint32_t value);
extern int qcom_vadc_decimation_from_dt(uint32_t value);
extern bool qcom_vadc_irq(unsigned irq,void*arg);
extern int qcom_vadc_probe(device*dev);
extern int qcom_vadc_remove(device*dev);

#endif

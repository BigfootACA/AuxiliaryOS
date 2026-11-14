/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SENSORS_ADC_QCOM_SPMI_RRADC_H
#define KERNEL_DRIVERS_SENSORS_ADC_QCOM_SPMI_RRADC_H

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
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/sensors/sensor.h>
#include<kernel/soc/qcom/pmic.h>

#define RR_ADC_CTL 0x52U
#define RR_ADC_CTL_CONTINUOUS_SEL BIT(3)
#define RR_ADC_LOG 0x53U
#define RR_ADC_LOG_CLR_CTRL BIT(0)

#define RR_ADC_BATT_ID_CTRL 0x60U
#define RR_ADC_BATT_ID_CTRL_CHANNEL_CONV BIT(0)
#define RR_ADC_BATT_ID_TRIGGER 0x61U
#define RR_ADC_BATT_ID_STS 0x62U
#define RR_ADC_BATT_ID_CFG 0x63U
#define RR_ADC_BATT_ID_SETTLE_MASK 0xe0U
#define RR_ADC_BATT_ID_5_LSB 0x66U

#define RR_ADC_BATT_THERM_STS 0x72U
#define RR_ADC_BATT_THERM_LSB 0x74U
#define RR_ADC_AUX_THERM_STS 0x82U
#define RR_ADC_SKIN_TEMP_LSB 0x50U

#define RR_ADC_USB_IN_V_TRIGGER 0x91U
#define RR_ADC_USB_IN_V_STS 0x92U
#define RR_ADC_USB_IN_V_LSB 0x94U
#define RR_ADC_USB_IN_I_STS 0x9aU
#define RR_ADC_USB_IN_I_LSB 0x9cU

#define RR_ADC_DC_IN_V_STS 0xa2U
#define RR_ADC_DC_IN_V_LSB 0xa4U
#define RR_ADC_DC_IN_I_STS 0xaaU
#define RR_ADC_DC_IN_I_LSB 0xacU

#define RR_ADC_PMI_DIE_TEMP_TRIGGER 0xb1U
#define RR_ADC_PMI_DIE_TEMP_STS 0xb2U
#define RR_ADC_PMI_DIE_TEMP_LSB 0xb4U
#define RR_ADC_CHARGER_TEMP_STS 0xbaU
#define RR_ADC_CHARGER_TEMP_LSB 0xbcU
#define RR_ADC_GPIO_STS 0xc2U
#define RR_ADC_GPIO_LSB 0xc4U

#define RR_ADC_TRIGGER_EVERY_CYCLE BIT(7)
#define RR_ADC_TRIGGER_CTL BIT(0)
#define RR_ADC_STS_CHANNEL_READING_MASK 0x03U
#define RR_ADC_STS_CHANNEL_STS BIT(1)

#define RR_ADC_BATT_ID_RANGE 820U
#define RR_ADC_CHAN_MSB 1024U
#define RR_ADC_FS_VOLTAGE_MV 2500U
#define RR_ADC_TEMP_FS_VOLTAGE_NUM INT64_C(5000000)
#define RR_ADC_TEMP_FS_VOLTAGE_DEN INT64_C(3)
#define RR_ADC_DIE_TEMP_OFFSET_UV INT64_C(601400)
#define RR_ADC_DIE_TEMP_SLOPE_UV_PER_MC INT64_C(2)
#define RR_ADC_TEMP_OFFSET_MC INT64_C(25000)
#define RR_ADC_VOLT_INPUT_FACTOR INT64_C(8)
#define RR_ADC_CURR_INPUT_FACTOR INT64_C(2000)
#define RR_ADC_CURR_USBIN_FACTOR_MILLI INT64_C(1886)
#define RR_ADC_GPIO_FS_UV INT64_C(5000000)

#define RR_ADC_CHG_TEMP_GF_OFFSET_UV INT64_C(1303168)
#define RR_ADC_CHG_TEMP_GF_SLOPE_UV_C INT64_C(3784)
#define RR_ADC_CHG_TEMP_SMIC_OFFSET_UV INT64_C(1338433)
#define RR_ADC_CHG_TEMP_SMIC_SLOPE_UV_C INT64_C(3655)
#define RR_ADC_CHG_TEMP_660_GF_OFFSET_UV INT64_C(1309001)
#define RR_ADC_CHG_TEMP_660_GF_SLOPE_UV_C INT64_C(3403)
#define RR_ADC_CHG_TEMP_660_TSMC_OFFSET_UV INT64_C(1295898)
#define RR_ADC_CHG_TEMP_660_TSMC_SLOPE_UV_C INT64_C(3596)
#define RR_ADC_CHG_TEMP_660_MX_OFFSET_UV INT64_C(1314779)
#define RR_ADC_CHG_TEMP_660_MX_SLOPE_UV_C INT64_C(3496)

#define RR_ADC_COHERENT_RETRIES 5U
#define RR_ADC_MAX_READ 16U
#define RR_ADC_READY_RETRIES 5U
#define RR_ADC_READY_DELAY_US 50000U
#define RR_ADC_BATT_ID_DELAY_COUNT 8U

#define PMI8998_SUBTYPE 0x15U
#define PM660_SUBTYPE 0x1bU

typedef enum rradc_channel_id{
	RR_ADC_BATT_ID=0,
	RR_ADC_BATT_THERM,
	RR_ADC_SKIN_TEMP,
	RR_ADC_USBIN_I,
	RR_ADC_USBIN_V,
	RR_ADC_DCIN_I,
	RR_ADC_DCIN_V,
	RR_ADC_DIE_TEMP,
	RR_ADC_CHG_TEMP,
	RR_ADC_GPIO,
	RR_ADC_CHAN_MAX,
}rradc_channel_id;

typedef struct rradc_channel{
	const char*label;
	uint8_t lsb;
	uint8_t status;
	uint8_t size;
	uint8_t trigger;
	uint8_t trigger_mask;
}rradc_channel;

typedef struct qcom_rradc{
	device*dev;
	spmi_device spmi;
	const qcom_spmi_pmic*pmic;
	uint16_t base;
	uint16_t batt_id_current_ua;
	mutex lock;
	struct sensor_device sensor;
	struct sensor_channel_spec sensor_channels[RR_ADC_CHAN_MAX];
}qcom_rradc;

extern const uint32_t rradc_batt_id_delays[RR_ADC_BATT_ID_DELAY_COUNT];
extern const rradc_channel rradc_channels[RR_ADC_CHAN_MAX];
extern int rradc_get_type(unsigned channel,enum sensor_type*type);
extern const struct sensor_ops rradc_sensor_ops;
extern int rradc_update(qcom_rradc*chip,unsigned offset,uint8_t mask,uint8_t value);

#endif

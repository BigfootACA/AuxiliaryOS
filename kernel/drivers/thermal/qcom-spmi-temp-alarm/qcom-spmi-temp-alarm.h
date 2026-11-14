/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_THERMAL_QCOM_SPMI_TEMP_ALARM_H
#define KERNEL_DRIVERS_THERMAL_QCOM_SPMI_TEMP_ALARM_H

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
#include<kernel/sensors/sensor.h>
#include<kernel/sensors/thermal.h>
#include<kernel/soc/spmi.h>

#define QPNP_TM_STAGE_COUNT 3U
#define QPNP_TM_REG_ALARM_CTRL 0x46U

typedef enum qpnp_tm_kind{
	QPNP_TM_GEN1,
	QPNP_TM_GEN2_V0,
	QPNP_TM_GEN2_V1,
	QPNP_TM_GEN2_V2,
	QPNP_TM_LITE,
}qpnp_tm_kind;

typedef struct qpnp_tm_chip{
	device*dev;
	spmi_device spmi;
	uint16_t base;
	qpnp_tm_kind kind;
	uint8_t subtype;
	uint8_t dig_major;
	uint8_t dig_minor;
	int temperature;
	int thresholds[QPNP_TM_STAGE_COUNT];
	unsigned stage;
	unsigned irq;
	unsigned absent_reports;
	struct sensor_channel*adc;
	thermal_device thermal;
	spinlock lock;
	bool initialized;
	bool require_stage2_shutdown;
	bool irq_registered;
}qpnp_tm_chip;

extern int qpnp_tm_read(qpnp_tm_chip*chip,unsigned offset,uint8_t*value);
extern int qpnp_tm_write(qpnp_tm_chip*chip,unsigned offset,uint8_t value);
extern int qpnp_tm_sync_thresholds(qpnp_tm_chip*chip);
extern int qpnp_tm_threshold_init(qpnp_tm_chip*chip);
extern int qpnp_tm_configure_trips(qpnp_tm_chip*chip);
extern int qpnp_tm_get_temp(thermal_device*thermal,unsigned channel,int*temperature);
extern bool qpnp_tm_irq(unsigned irq,void*arg);
extern int qpnp_tm_cleanup(qpnp_tm_chip*chip);
extern int qpnp_tm_identify(qpnp_tm_chip*chip);
extern const thermal_ops qpnp_tm_ops;

#endif

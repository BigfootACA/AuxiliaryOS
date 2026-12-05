/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_THERMAL_QCOM_TSENS_V2_H
#define KERNEL_DRIVERS_THERMAL_QCOM_TSENS_V2_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/storage/eeprom.h>
#include<kernel/sensors/thermal.h>

#define TSENS_MAX_SENSORS 16U
#define TSENS_SROT_CTRL 0x0004U
#define TSENS_SROT_CTRL_SENSOR_EN_SHIFT 3U

typedef struct qcom_tsens_variant{
	uint8_t sensor_base;
	uint8_t sensors;
	int trip_min;
	int trip_max;
	bool combined;
	bool no_rpm;
}qcom_tsens_variant;

typedef struct qcom_tsens{
	device*dev;
	uint8_t*tm;
	uint8_t*srot;
	device_mem*tm_res;
	device_mem*srot_res;
	size_t tm_size;
	size_t srot_size;
	const qcom_tsens_variant*variant;
	thermal_device thermal;
	spinlock lock;
	uint32_t sensor_mask;
	unsigned irq[2];
	unsigned irq_count;
	uint8_t sensor_base;
	uint8_t sensors;
	uint8_t version_major;
	uint16_t version_minor;
	bool irq_registered[2];
	bool watchdog;
#ifdef CONFIG_FULL_SELFTEST
	void(*test_tm_write)(struct qcom_tsens*,unsigned,uint32_t);
#endif
}qcom_tsens;

extern const qcom_tsens_variant tsens_v2_generic;
extern const qcom_tsens_variant tsens_v2_ipq8074;
extern const qcom_tsens_variant tsens_v2_ipq5332;
extern const qcom_tsens_variant tsens_v2_ipq5424;
extern const thermal_ops tsens_thermal_ops;
extern bool tsens_uplow_irq(unsigned irq,void*arg);
extern bool tsens_critical_irq(unsigned irq,void*arg);
extern bool tsens_combined_irq(unsigned irq,void*arg);
extern int tsens_register_one_irq(
	qcom_tsens*tsens,unsigned slot,const char*name,const char*alias,irq_handler handler
);
extern int tsens_prepare_hardware(qcom_tsens*tsens);
extern int tsens_cleanup(qcom_tsens*tsens);

#endif

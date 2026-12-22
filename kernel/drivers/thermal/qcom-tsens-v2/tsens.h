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
#define TSENS_SLOPE_DEFAULT 3200
#define TSENS_SLOPE_FACTOR 1000
#define TSENS_CAL_DEGC_PT1 30
#define TSENS_CAL_DEGC_PT2 120
#define TSENS_CALIB_NONE 0U
#define TSENS_CALIB_ONE_POINT 1U
#define TSENS_CALIB_ONE_POINT_2 2U
#define TSENS_CALIB_TWO_POINT 3U
#define TSENS_CALIB_ONE_POINT_2_NO_OFFSET 6U
#define TSENS_CALIB_TWO_POINT_NO_OFFSET 7U

typedef struct qcom_tsens qcom_tsens;
typedef struct qcom_tsens_layout qcom_tsens_layout;
typedef struct qcom_tsens_ops qcom_tsens_ops;
typedef struct qcom_tsens_variant qcom_tsens_variant;
typedef struct tsens_legacy_value tsens_legacy_value;
typedef struct tsens_legacy_format tsens_legacy_format;

struct tsens_legacy_value{
	uint8_t index;
	uint8_t shift;
	bool second;
};

struct tsens_legacy_format{
	uint8_t base_len;
	uint8_t base_shift;
	uint8_t sp_len;
	tsens_legacy_value mode;
	tsens_legacy_value invalid;
	tsens_legacy_value base[2];
	tsens_legacy_value sp[TSENS_MAX_SENSORS][2];
};

struct qcom_tsens_layout{
	unsigned srot_hw_version;
	unsigned srot_ctrl;
	unsigned srot_measure_period;
	unsigned srot_conversion;
	unsigned tm_int_enable;
	unsigned tm_uplow_status;
	unsigned tm_uplow_clear;
	unsigned tm_uplow_mask;
	unsigned tm_critical_status;
	unsigned tm_critical_clear;
	unsigned tm_critical_mask;
	unsigned tm_uplow_threshold;
	unsigned tm_critical_threshold;
	unsigned tm_sensor_status;
	unsigned tm_trdy;
	unsigned tm_watchdog_log;
	unsigned threshold_stride;
	unsigned sensor_stride;
	unsigned temp_shift;
	unsigned valid_shift;
	unsigned trdy_shift;
	unsigned sensor_enable_shift;
	uint32_t temp_mask;
	uint32_t sensor_enable_mask;
	bool temp_signed;
};

struct qcom_tsens_ops{
	int(*init)(qcom_tsens*tsens);
	int(*calibrate)(qcom_tsens*tsens);
	int(*get_temp)(qcom_tsens*tsens,unsigned sensor,int*millidegrees);
	int(*set_high_trip)(qcom_tsens*tsens,unsigned sensor,int millidegrees);
	int(*set_trips)(qcom_tsens*tsens,unsigned sensor,int low,int high);
	bool(*uplow_irq)(qcom_tsens*tsens);
	bool(*critical_irq)(qcom_tsens*tsens);
	void(*disable)(qcom_tsens*tsens);
};

struct qcom_tsens_variant{
	const qcom_tsens_ops*ops;
	const qcom_tsens_layout*layout;
	uint32_t hw_mask;
	uint8_t sensor_base;
	uint8_t sensors;
	int trip_min;
	int trip_max;
	bool combined;
	bool no_rpm;
};

struct qcom_tsens{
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
	uint8_t sensor_ids[TSENS_MAX_SENSORS];
	unsigned irq[2];
	unsigned irq_count;
	uint8_t sensor_first;
	uint8_t sensor_last;
	uint8_t sensor_count;
	uint8_t version_major;
	uint16_t version_minor;
	int slope[TSENS_MAX_SENSORS];
	int offset[TSENS_MAX_SENSORS];
	bool irq_registered[2];
	bool watchdog;
#ifdef CONFIG_FULL_SELFTEST
	void(*test_tm_write)(struct qcom_tsens*,unsigned,uint32_t);
#endif
};

extern const qcom_tsens_layout tsens_v2_layout;
extern const qcom_tsens_ops tsens_v2_ops;
extern const qcom_tsens_ops tsens_v2_no_rpm_ops;
extern const qcom_tsens_variant tsens_v2_generic;
extern const qcom_tsens_variant tsens_v2_ipq8074;
extern const qcom_tsens_variant tsens_v2_ipq5332;
extern const qcom_tsens_variant tsens_v2_ipq5424;
extern const qcom_tsens_layout tsens_v0_1_layout;
extern const qcom_tsens_ops tsens_v0_1_ops;
extern const qcom_tsens_variant tsens_v0_1_msm8916;
extern int tsens_calibrate_named(qcom_tsens*tsens,unsigned shift);
extern int tsens_calibrate_legacy(qcom_tsens*tsens,const tsens_legacy_format*format);
extern int tsens_calibrate_compute(
	qcom_tsens*tsens,const uint32_t*p1,const uint32_t*p2,unsigned mode
);
extern int tsens_code_to_millidegrees(
	const qcom_tsens*tsens,unsigned sensor,uint32_t code,int*millidegrees
);
extern int tsens_millidegrees_to_code(
	const qcom_tsens*tsens,unsigned sensor,int millidegrees,uint32_t*code
);
extern const thermal_ops tsens_thermal_ops;
extern bool tsens_uplow_irq(unsigned irq,void*arg);
extern bool tsens_critical_irq(unsigned irq,void*arg);
extern bool tsens_combined_irq(unsigned irq,void*arg);
extern int tsens_register_one_irq(
	qcom_tsens*tsens,unsigned slot,const char*name,const char*alias,irq_handler handler
);
extern int tsens_map_channel(qcom_tsens*tsens,unsigned channel,unsigned*sensor);
extern int tsens_prepare_hardware(qcom_tsens*tsens);
extern int tsens_cleanup(qcom_tsens*tsens);

#endif

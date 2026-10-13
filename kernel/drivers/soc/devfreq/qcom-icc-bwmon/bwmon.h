/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_DEVFREQ_QCOM_ICC_BWMON_H
#define KERNEL_DRIVERS_SOC_DEVFREQ_QCOM_ICC_BWMON_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/devfreq_event.h>
#include<platform.h>

#define BWMON_MSEC_PER_SEC 1000U
#define BWMON_ZONE_COUNT 4U
#define BWMON_THRESHOLD_MASK 0xfffU

typedef struct qcom_bwmon_layout{
	uint32_t irq_status;
	uint32_t irq_clear;
	uint32_t irq_enable;
	uint32_t enable;
	uint32_t clear;
	uint32_t sample_window;
	uint32_t threshold_high;
	uint32_t threshold_med;
	uint32_t threshold_low;
	uint32_t zone_actions;
	uint32_t threshold_count;
	uint32_t zone_max;
	uint32_t sample_window_mask;
	uint8_t irq_shift;
}qcom_bwmon_layout;

typedef struct qcom_bwmon_data{
	const qcom_bwmon_layout*layout;
	uint32_t global_irq_clear;
	uint32_t global_irq_enable;
	uint32_t sample_ms;
	uint32_t count_unit_kb;
	uint8_t zone1_thres_count;
	uint8_t zone3_thres_count;
	bool has_global_irq;
	bool separate_global;
	bool force_clear;
}qcom_bwmon_data;

typedef struct qcom_bwmon{
	device*dev;
	const qcom_bwmon_data*data;
	uint8_t*base;
	size_t size;
	uint8_t*global_base;
	size_t global_size;
	uint32_t threshold;
	uint32_t cached_max;
	unsigned irq;
	irq_type irq_type;
	spinlock state_lock;
	devfreq_event_device event;
	devfreq_event_desc desc;
	bool irq_registered;
	bool event_registered;
	bool enabled;
	bool stopping;
}qcom_bwmon;

extern const qcom_bwmon_data msm8998_bwmon_data;
extern const qcom_bwmon_data sdm845_cpu_bwmon_data;
extern const qcom_bwmon_data sdm845_llcc_bwmon_data;
extern const qcom_bwmon_data sc7280_llcc_bwmon_data;
extern const devfreq_event_ops bwmon_event_ops;
extern void bwmon_stop(qcom_bwmon*bwmon);
extern bool bwmon_irq(unsigned irq,void*arg);
extern int bwmon_parse_min_bw(qcom_bwmon*bwmon,uint32_t*minimum);

#endif

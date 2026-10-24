/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_CPU_QCOM_CPUFREQ_HW_H
#define KERNEL_DRIVERS_SOC_CPU_QCOM_CPUFREQ_HW_H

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
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/cpufreq.h>
#include<platform.h>

#define QCOM_CPUFREQ_LUT_MAX_ENTRIES 40U
#define QCOM_CPUFREQ_MAX_DOMAINS 4U
#define QCOM_CPUFREQ_CLK_HW_DIV 2U

#define QCOM_CPUFREQ_LUT_SRC_SHIFT 30U
#define QCOM_CPUFREQ_LUT_SRC_MASK 3U
#define QCOM_CPUFREQ_LUT_L_VAL_MASK 0xffU
#define QCOM_CPUFREQ_LUT_CORE_SHIFT 16U
#define QCOM_CPUFREQ_LUT_CORE_MASK 7U
#define QCOM_CPUFREQ_LUT_VOLT_MASK 0xfffU
#define QCOM_CPUFREQ_LUT_TURBO_IND 1U
#define QCOM_CPUFREQ_GT_IRQ_STATUS BIT(2)

typedef struct qcom_cpufreq_soc_data{
	uint32_t reg_enable;
	uint32_t reg_domain_state;
	uint32_t reg_dcvs_ctrl;
	uint32_t reg_freq_lut;
	uint32_t reg_volt_lut;
	uint32_t reg_intr_clr;
	uint32_t reg_current_vote;
	uint32_t reg_perf_state;
	uint8_t lut_row_size;
	bool downstream;
	uint64_t lmh_clear_phys[2];
}qcom_cpufreq_soc_data;

typedef struct qcom_cpufreq_lut_entry{
	uint32_t raw_frequency;
	uint32_t raw_voltage;
	uint64_t frequency_hz;
	uint32_t microvolt;
	uint8_t source;
	uint8_t lval;
	uint8_t core_count;
	bool selectable;
	bool boost;
}qcom_cpufreq_lut_entry;

typedef struct qcom_cpufreq_hw qcom_cpufreq_hw;

typedef struct qcom_cpufreq_domain{
	qcom_cpufreq_hw*owner;
	uint8_t*base;
	uint64_t length;
	qcom_cpufreq_lut_entry lut[QCOM_CPUFREQ_LUT_MAX_ENTRIES];
	size_t lut_count;
	size_t selectable_count;
	cpu**cpus;
	size_t cpu_count;
	cpufreq_domain*frequency_domain;
	clk_hw clock_hw;
	char clock_name[32];
	char irq_name[32];
	unsigned irq;
	uint64_t last_throttled_rate;
	bool enabled;
	bool per_core_dcvs;
	bool clock_registered;
	bool irq_registered;
	bool stopping;
	delayed_work throttle;
	void*clear_mapping;
	uint8_t*clear_reg;
}qcom_cpufreq_domain;

struct qcom_cpufreq_hw{
	device*dev;
	const qcom_cpufreq_soc_data*soc;
	uint64_t xo_rate;
	uint64_t alternate_rate;
	qcom_cpufreq_domain domains[QCOM_CPUFREQ_MAX_DOMAINS];
	clk_hw*clock_slots[QCOM_CPUFREQ_MAX_DOMAINS];
	clk_provider clock_provider;
	size_t domain_count;
	bool provider_registered;
};

extern const qcom_cpufreq_soc_data qcom_cpufreq_v1;
extern const qcom_cpufreq_soc_data qcom_cpufreq_osm_v2;
extern const qcom_cpufreq_soc_data qcom_cpufreq_epss;
extern const cpufreq_domain_ops qcom_cpufreq_domain_ops;
extern const clk_ops qcom_cpufreq_clock_ops;
extern int qcom_cpufreq_resource_required(qcom_cpufreq_domain*domain);
extern int qcom_cpufreq_read_lut(qcom_cpufreq_domain*domain);
extern int qcom_cpufreq_build_opps(qcom_cpufreq_domain*domain,cpufreq_opp**out,size_t*out_count,size_t*out_icc_count);
extern int qcom_cpufreq_collect_cpus(qcom_cpufreq_hw*owner);
extern int qcom_cpufreq_validate_shared_opps(qcom_cpufreq_domain*domain);
extern int qcom_cpufreq_register_irq(qcom_cpufreq_domain*domain,unsigned index);
extern int qcom_cpufreq_lmh_poll_once(qcom_cpufreq_domain*domain,bool*recovered);
extern int qcom_cpufreq_read_clock(device*dev,const char*name,uint64_t*rate);
extern void qcom_cpufreq_cleanup(qcom_cpufreq_hw*owner);

#endif

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_SOC_CPU_CPUFREQ_DT_H
#define _KERNEL_DRIVERS_SOC_CPU_CPUFREQ_DT_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/core/driver.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/clock.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/cpufreq.h>

typedef struct cpufreq_dt cpufreq_dt;
typedef struct cpufreq_dt_domain cpufreq_dt_domain;

typedef enum cpufreq_dt_opp_variant{
	CPUFREQ_DT_OPP_GENERIC,
	CPUFREQ_DT_OPP_SUN50I_H6,
	CPUFREQ_DT_OPP_SUN50I_A100,
	CPUFREQ_DT_OPP_SUN50I_H616,
}cpufreq_dt_opp_variant;

struct cpufreq_dt_domain{
	cpufreq_dt*owner;
	of_node table;
	device consumer;
	cpu**cpus;
	size_t cpu_count;
	cpufreq_opp*opps;
	size_t opp_count;
	size_t icc_count;
	clk*clock;
	regulator*supply;
	cpufreq_domain*frequency_domain;
	uint32_t transition_latency_ns;
	uint64_t suspend_rate_hz;
	bool shared;
};

struct cpufreq_dt{
	device*dev;
	cpufreq_dt_domain*domains;
	size_t domain_count;
};

extern cpufreq_dt_opp_variant cpufreq_dt_table_variant(of_node*table);
extern int cpufreq_dt_cpu_table(cpu*processor,of_node*table,bool*shared);
extern int cpufreq_dt_collect_cpus(cpufreq_dt*owner);
extern int cpufreq_dt_opp_config(cpufreq_dt_domain*domain,cpufreq_opp_parse_config*config,uint32_t*supported_hw,char*property_name,size_t property_name_size);
extern int cpufreq_dt_domain_init(cpufreq_dt_domain*domain,size_t index);
extern int cpufreq_dt_unregister_domains(cpufreq_dt*owner);
extern void cpufreq_dt_release(cpufreq_dt*owner);

#endif

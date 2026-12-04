/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CPUFREQ_H
#define _KERNEL_CPUFREQ_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef struct cpu cpu;
typedef struct device device;
typedef struct cpufreq_domain cpufreq_domain;
typedef struct cpufreq_domain_ops cpufreq_domain_ops;
typedef struct cpufreq_domain_config cpufreq_domain_config;
typedef struct cpufreq_opp cpufreq_opp;
typedef struct cpufreq_opp_parse_config cpufreq_opp_parse_config;
typedef struct cpufreq_policy cpufreq_policy;
typedef struct cpufreq_governor cpufreq_governor;
typedef struct thermal_cooling_device thermal_cooling_device;
extern void cpufreq_sched_update(cpu*processor);
extern void cpufreq_sched_idle(cpu*processor);

struct cpufreq_governor{
	const char*name;
	int(*start)(cpufreq_policy*policy);
	void(*stop)(cpufreq_policy*policy);
	int(*limits)(cpufreq_policy*policy);
	int(*update)(cpufreq_policy*policy,uint64_t now);
};

struct cpufreq_policy{
	cpufreq_domain*domain;
	const cpufreq_governor*governor;
	uint64_t min,max,cur;
	uint64_t user_min,user_max;
	uint64_t last_update;
	unsigned rate_limit_ms;
};

struct cpufreq_opp{
	uint64_t frequency_hz;
	uint32_t microvolt;
	uint32_t microvolt_min;
	uint32_t microvolt_max;
	uint32_t clock_latency_ns;
	uint32_t*peak_kbps;
	size_t peak_count;
	unsigned driver_index;
	bool boost;
	bool suspend;
};

struct cpufreq_opp_parse_config{
	/* One bit mask per platform-defined hardware hierarchy level. */
	const uint32_t*supported_hw;
	size_t supported_hw_count;
	/* Optional OPP property suffix, for example "speed2". */
	const char*prop_name;
};

struct cpufreq_domain_ops{
	int(*get_driver_index)(cpufreq_domain*domain,unsigned*index);
	int(*set_driver_index)(cpufreq_domain*domain,unsigned index);
	/* Optional scheduler-context transition for domains without ICC votes. */
	int(*fast_switch)(cpufreq_domain*domain,unsigned index);
	/* Optional actual rate, for hardware throttling independent of the vote. */
	int(*read_rate)(cpufreq_domain*domain,uint64_t*rate_hz);
};

struct cpufreq_domain_config{
	const char*name;
	device*dev;
	cpu**cpus;
	size_t cpu_count;
	const cpufreq_opp*opps;
	size_t opp_count;
	size_t icc_count;
	const cpufreq_domain_ops*ops;
	void*driver_data;
	bool boost_enabled;
};

/* Parse and sort the operating-points-v2 table referenced by a CPU node. */
extern int cpufreq_opp_table_parse_v2(
	cpu*processor,cpufreq_opp**opps,size_t*opp_count,size_t*icc_count
);
extern int cpufreq_opp_table_parse_v2_config(
	cpu*processor,const cpufreq_opp_parse_config*config,cpufreq_opp**opps,
	size_t*opp_count,size_t*icc_count
);
extern void cpufreq_opp_table_free(cpufreq_opp*opps,size_t opp_count);

extern cpufreq_domain*cpufreq_domain_register(
	const cpufreq_domain_config*config);
extern int cpufreq_domain_unregister(cpufreq_domain*domain);
extern void*cpufreq_domain_driver_data(cpufreq_domain*domain);
extern size_t cpufreq_domain_opp_count(const cpufreq_domain*domain);
extern const cpufreq_opp*cpufreq_domain_get_opp(
	const cpufreq_domain*domain,size_t index);
extern int cpufreq_domain_get_rate(cpufreq_domain*domain,uint64_t*rate_hz);
extern int64_t cpufreq_domain_round_rate(
	cpufreq_domain*domain,uint64_t rate_hz
);
extern int cpufreq_domain_set_rate(cpufreq_domain*domain,uint64_t rate_hz);
extern int cpufreq_domain_set_opp(cpufreq_domain*domain,size_t index);
extern int cpufreq_domain_enable_boost(cpufreq_domain*domain,bool enable);
/* Task-context APIs; frequencies are Hz, get returns a policy snapshot. */
extern int cpufreq_policy_get(cpufreq_domain*domain,cpufreq_policy*policy);
extern int cpufreq_set_governor(cpufreq_domain*domain,const char*name);
extern int cpufreq_set_limits(cpufreq_domain*domain,uint64_t min,uint64_t max);
extern const char*cpufreq_policy_path(cpufreq_domain*domain);
extern thermal_cooling_device*cpufreq_cooling_device(cpufreq_domain*domain,size_t cpu_index);
extern int cpufreq_domain_set_hw_limit(cpufreq_domain*domain,uint64_t max_hz);
extern int cpufreq_domain_get_requested_rate(cpufreq_domain*domain,uint64_t*rate_hz);

extern cpufreq_domain*cpufreq_cpu_get_domain(cpu*processor);
extern int cpufreq_cpu_get_rate(cpu*processor,uint64_t*rate_hz);
extern int64_t cpufreq_cpu_round_rate(cpu*processor,uint64_t rate_hz);
extern int cpufreq_cpu_set_rate(cpu*processor,uint64_t rate_hz);

#endif

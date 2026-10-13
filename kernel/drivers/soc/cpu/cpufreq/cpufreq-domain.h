/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_SOC_CPU_CPUFREQ_DOMAIN_H
#define _KERNEL_DRIVERS_SOC_CPU_CPUFREQ_DOMAIN_H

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
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/cpufreq.h>
#include<kernel/soc/interconnect.h>

struct cpufreq_domain{
	char name[64];
	device*dev;
	device consumer;
	cpu**cpus;
	size_t cpu_count;
	cpufreq_opp*opps;
	size_t opp_count;
	icc_path**paths;
	uint32_t*current_peak;
	size_t icc_count;
	size_t current_opp;
	unsigned current_driver_index;
	const cpufreq_domain_ops*ops;
	void*driver_data;
	mutex lock;
	cpufreq_domain*next;
	unsigned cpu_users;
	bool boost_enabled;
	bool registered;
	bool unregistering;
};

extern void cpufreq_opp_sort(cpufreq_opp*opps,size_t count);
extern cpufreq_domain*cpufreq_domain_acquire_cpu(cpu*processor);
extern void cpufreq_domain_release_cpu(cpufreq_domain*domain);

#endif

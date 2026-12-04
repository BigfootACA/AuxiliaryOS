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
#include<kernel/soc/dvfs.h>
#include<kernel/sensors/thermal.h>
#include<kernel/task/workqueue.h>

typedef struct sugov_cpu{
	uint64_t time,busy;
	unsigned util;
	bool valid;
}sugov_cpu;

typedef struct cpufreq_cooling{
	device dev;
	thermal_cooling_device cooling;
	cpufreq_domain*domain;
	unsigned state;
}cpufreq_cooling;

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
	size_t requested_opp;
	size_t hw_limit;
	size_t firmware_limit;
	unsigned current_driver_index;
	const cpufreq_domain_ops*ops;
	void*driver_data;
	mutex lock;
	cpufreq_policy policy;
	delayed_work policy_work;
	dvfs_interface bus;
	sugov_cpu*samples;
	cpufreq_cooling*cooling;
	bool policy_live;
	bool policy_pending;
	bool policy_idle_needed;
	bool policy_idle_requested;
	uint64_t policy_sampled;
	cpufreq_domain*next;
	unsigned cpu_users;
	bool boost_enabled;
	bool registered;
	bool unregistering;
};

extern void cpufreq_opp_sort(cpufreq_opp*opps,size_t count);
extern cpufreq_domain*cpufreq_domain_acquire_cpu(cpu*processor);
extern void cpufreq_domain_release_cpu(cpufreq_domain*domain);
extern void cpufreq_domain_sync_cpu(cpufreq_domain*domain);
extern int cpufreq_policy_init(cpufreq_domain*domain);
extern int cpufreq_policy_exit(cpufreq_domain*domain);
extern int cpufreq_policy_recompute(cpufreq_domain*domain);
extern void cpufreq_policy_publish(cpufreq_domain*domain);
extern int cpufreq_set_opp_locked(cpufreq_domain*domain,size_t target);
extern size_t cpufreq_effective_opp(cpufreq_domain*domain,size_t target);
extern unsigned sugov_update_single(sugov_cpu*sample,uint64_t now,uint64_t busy);
extern int sugov_update_shared(cpufreq_policy*policy,uint64_t now);
extern int cpufreq_apply_limits_locked(cpufreq_domain*domain);

#endif

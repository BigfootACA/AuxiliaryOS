/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* CPU-oriented wrappers for shared CPU frequency domains. */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/soc/cpufreq.h>
#include"cpufreq-domain.h"

cpufreq_domain*cpufreq_cpu_get_domain(cpu*processor){
	cpufreq_domain*domain=cpufreq_domain_acquire_cpu(processor);
	cpufreq_domain_release_cpu(domain);
	return domain;
}

int cpufreq_cpu_get_rate(cpu*processor,uint64_t*rate_hz){
	cpufreq_domain*domain=cpufreq_domain_acquire_cpu(processor);
	int r;
	if(!domain)return errno?:ENODEV;
	r=cpufreq_domain_get_rate(domain,rate_hz);
	cpufreq_domain_release_cpu(domain);
	return r;
}

int64_t cpufreq_cpu_round_rate(cpu*processor,uint64_t rate_hz){
	cpufreq_domain*domain=cpufreq_domain_acquire_cpu(processor);
	int64_t r;
	if(!domain)return -(errno?:ENODEV);
	r=cpufreq_domain_round_rate(domain,rate_hz);
	cpufreq_domain_release_cpu(domain);
	return r;
}

int cpufreq_cpu_set_rate(cpu*processor,uint64_t rate_hz){
	cpufreq_domain*domain=cpufreq_domain_acquire_cpu(processor);
	int r;
	if(!domain)return errno?:ENODEV;
	r=cpufreq_domain_set_rate(domain,rate_hz);
	cpufreq_domain_release_cpu(domain);
	return r;
}

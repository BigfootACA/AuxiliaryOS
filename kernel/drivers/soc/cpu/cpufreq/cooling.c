/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"cpufreq-domain.h"
#include<stdlib.h>
#include<stdio.h>
#include<string.h>

int cpufreq_apply_limits_locked(cpufreq_domain*domain){
	return cpufreq_set_opp_locked(domain,domain->requested_opp);
}

int cpufreq_domain_set_hw_limit(cpufreq_domain*domain,uint64_t max_hz){
	size_t limit=0,old;
	int r;
	if(!domain)return EINVAL;
	if(dvfs_in_atomic())return EWOULDBLOCK;
	if((r=mutex_lock(&domain->lock))!=0)return r;
	if(!domain->registered||domain->unregistering){r=ENODEV;goto out;}
	for(size_t i=0;i<domain->opp_count;i++)
		if(!max_hz||domain->opps[i].frequency_hz<=max_hz)limit=i;
	old=domain->hw_limit;
	domain->hw_limit=limit;
	r=cpufreq_apply_limits_locked(domain);
	if(r)domain->hw_limit=old;
	else cpufreq_policy_publish(domain);
	out:
	mutex_unlock(&domain->lock);
	return r;
}

int cpufreq_domain_get_requested_rate(cpufreq_domain*domain,uint64_t*rate_hz){
	int r;
	if(!domain||!rate_hz)return EINVAL;
	if((r=mutex_lock(&domain->lock))!=0)return r;
	if(!domain->registered||domain->unregistering)r=ENODEV;
	else *rate_hz=domain->opps[domain->requested_opp].frequency_hz;
	mutex_unlock(&domain->lock);
	return r;
}

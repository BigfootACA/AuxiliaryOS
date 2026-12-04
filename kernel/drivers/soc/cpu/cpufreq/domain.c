/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic CPU frequency-domain lifecycle and operating-point transitions. */

#define TAG "cpufreq"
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
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpufreq.h>
#include<kernel/soc/interconnect.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<platform.h>
#include"cpufreq-domain.h"

static spinlock cpufreq_lock=spinlock_initiator;
static cpufreq_domain*cpufreq_domains;

static int cpufreq_firmware_limit(cpufreq_domain*domain){
	uint64_t maximum=UINT64_MAX;
	for(size_t i=0;i<domain->cpu_count;i++){
		of_node*node=&domain->cpus[i]->of;
		uint32_t khz;
		int r=of_read_u32(node,"max-frequency-khz",&khz);
		if(r==-FDT_ERR_NOTFOUND)continue;
		if(r||of_count_u32(node,"max-frequency-khz")!=1||!khz)return EINVAL;
		maximum=MIN(maximum,(uint64_t)khz*1000U);
	}
	for(size_t i=domain->opp_count;i>0;i--){
		if(domain->opps[i-1].frequency_hz>maximum)continue;
		/* Keep the ceiling independent of the current boost setting. */
		for(size_t usable=i;usable>0;usable--){
			if(domain->opps[usable-1].boost&&!domain->boost_enabled)continue;
			domain->firmware_limit=i-1;
			return 0;
		}
		break;
	}
	return ERANGE;
}

static int cpufreq_copy_opps(cpufreq_domain*domain,const cpufreq_domain_config*config){
	if(config->opp_count>SIZE_MAX/sizeof(*domain->opps))return EOVERFLOW;
	domain->opps=zalloc(config->opp_count*sizeof(*domain->opps));
	if(!domain->opps)return ENOMEM;
	domain->opp_count=config->opp_count;
	for(size_t i=0;i<config->opp_count;i++){
		const cpufreq_opp*source=&config->opps[i];
		cpufreq_opp*target=&domain->opps[i];
		*target=*source;
		target->peak_kbps=NULL;
		if(source->peak_count){
			target->peak_kbps=memdup(source->peak_kbps,source->peak_count*sizeof(*source->peak_kbps));
			if(!target->peak_kbps)return ENOMEM;
		}
	}
	cpufreq_opp_sort(domain->opps,domain->opp_count);
	return 0;
}

static size_t cpufreq_driver_opp(const cpufreq_domain*domain,unsigned driver_index){
	size_t nearest=0;
	uint64_t difference=UINT64_MAX;
	for(size_t i=0;i<domain->opp_count;i++){
		uint64_t current;
		if(domain->opps[i].driver_index==driver_index)return i;
		current=domain->opps[i].driver_index>driver_index?domain->opps[i].driver_index-driver_index:driver_index-domain->opps[i].driver_index;
		if(current<difference){
			difference=current;
			nearest=i;
		}
	}
	return nearest;
}

static size_t cpufreq_nearest_opp(const cpufreq_domain*domain,uint64_t rate_hz){
	size_t nearest=SIZE_MAX;
	uint64_t difference=UINT64_MAX;
	for(size_t i=0;i<domain->opp_count;i++){
		uint64_t frequency=domain->opps[i].frequency_hz;
		uint64_t current;
		if(domain->opps[i].boost&&!domain->boost_enabled)continue;
		if(domain->policy.max&&(frequency<domain->policy.min||frequency>domain->policy.max))continue;
		current=frequency>rate_hz?frequency-rate_hz:rate_hz-frequency;
		if(current<difference||(current==difference&&nearest!=SIZE_MAX&&frequency<domain->opps[nearest].frequency_hz)){
			difference=current;
			nearest=i;
		}
	}
	return nearest;
}

static int cpufreq_vote(cpufreq_domain*domain,const uint32_t*new_peak,const uint32_t*old_peak){
	int r,rollback;
	size_t i;
	for(i=0;i<domain->icc_count;i++){
		if(new_peak[i]==old_peak[i])continue;
		if((r=icc_set_bw(domain->paths[i],0,new_peak[i]))!=0)goto fail;
	}
	return 0;
fail:
	while(i--){
		if(new_peak[i]==old_peak[i])continue;
		rollback=icc_set_bw(domain->paths[i],0,old_peak[i]);
		if(rollback)dev_warn(domain->dev,"%s: interconnect rollback failed: %s",domain->name,strerror(rollback));
	}
	return r;
}

size_t cpufreq_effective_opp(cpufreq_domain*domain,size_t target){
	if(unlikely(target>=domain->opp_count||domain->firmware_limit>=domain->opp_count))return SIZE_MAX;
	target=MIN(target,MIN(domain->hw_limit,domain->firmware_limit));
	if(domain->cooling)for(size_t i=0;i<domain->cpu_count;i++)
		target=MIN(target,domain->opp_count-1-domain->cooling[i].state);
	while(domain->opps[target].boost&&!domain->boost_enabled){
		if(!target)return SIZE_MAX;
		target--;
	}
	return target;
}

int cpufreq_set_opp_locked(cpufreq_domain*domain,size_t requested){
	const cpufreq_opp*opp,*old_opp;
	unsigned old_driver;
	size_t old,target=cpufreq_effective_opp(domain,requested);
	bool scale_up;
	int r,rollback;
	if(target==SIZE_MAX)return ERANGE;
	opp=&domain->opps[target];
	if((r=domain->ops->get_driver_index(domain,&old_driver))!=0)return r;
	old=cpufreq_driver_opp(domain,old_driver);
	old_opp=&domain->opps[old];
	if(old_driver==opp->driver_index){
		if(domain->icc_count&&(r=cpufreq_vote(domain,opp->peak_kbps,domain->current_peak))!=0)return r;
		if(domain->icc_count)memcpy(domain->current_peak,opp->peak_kbps,domain->icc_count*sizeof(*domain->current_peak));
		domain->current_driver_index=old_driver;
		domain->current_opp=target;
		domain->policy.cur=opp->frequency_hz;
		domain->requested_opp=requested;
		return 0;
	}
	scale_up=opp->frequency_hz>old_opp->frequency_hz;
	if(scale_up&&domain->icc_count&&(r=cpufreq_vote(domain,opp->peak_kbps,domain->current_peak))!=0)return r;
	if((r=domain->ops->set_driver_index(domain,opp->driver_index))!=0){
		rollback=domain->ops->set_driver_index(domain,old_driver);
		if(rollback)dev_warn(domain->dev,"%s: hardware rollback failed: %s",domain->name,strerror(rollback));
		if(scale_up&&domain->icc_count){
			rollback=cpufreq_vote(domain,domain->current_peak,opp->peak_kbps);
			if(rollback)dev_warn(domain->dev,"%s: interconnect rollback failed: %s",domain->name,strerror(rollback));
		}
		return r;
	}
	if(!scale_up&&domain->icc_count&&(r=cpufreq_vote(domain,opp->peak_kbps,domain->current_peak))!=0){
		rollback=domain->ops->set_driver_index(domain,old_driver);
		if(rollback)dev_warn(domain->dev,"%s: hardware rollback failed: %s",domain->name,strerror(rollback));
		return r;
	}
	if(domain->icc_count)memcpy(domain->current_peak,opp->peak_kbps,domain->icc_count*sizeof(*domain->current_peak));
	domain->current_driver_index=opp->driver_index;
	domain->current_opp=target;
	domain->policy.cur=opp->frequency_hz;
	domain->requested_opp=requested;
	return 0;
}

static void cpufreq_domain_free(cpufreq_domain*domain){
	if(!domain)return;
	if(domain->paths)for(size_t i=0;i<domain->icc_count;i++)icc_put(domain->paths[i]);
	free(domain->paths);
	free(domain->current_peak);
	cpufreq_opp_table_free(domain->opps,domain->opp_count);
	free(domain->cpus);
	free(domain);
}

cpufreq_domain*cpufreq_domain_register(const cpufreq_domain_config*config){
	cpufreq_domain*domain,*other;
	unsigned driver_index;
	uintn_t irq_flags;
	size_t current;
	int r;
	bool has_nonboost=false,invalid=!config||!config->dev||!config->cpus||!config->cpu_count||!config->opps||!config->opp_count;
	if(!invalid)invalid=!config->ops||!config->ops->get_driver_index||!config->ops->set_driver_index;
	if(unlikely(invalid))EPRET(EINVAL);
	if(config->icc_count>SIZE_MAX/sizeof(icc_path*)||config->icc_count>SIZE_MAX/sizeof(uint32_t)||config->icc_count>UINT_MAX)EPRET(EOVERFLOW);
	for(size_t i=0;i<config->opp_count;i++){
		const cpufreq_opp*opp=&config->opps[i];
		uint32_t min_uv=opp->microvolt_min?:opp->microvolt;
		uint32_t max_uv=opp->microvolt_max?:opp->microvolt;
		if(!opp->frequency_hz||opp->frequency_hz>(uint64_t)INT64_MAX||opp->peak_count!=config->icc_count||(opp->peak_count&&!opp->peak_kbps))
			EPRET(EINVAL);
		invalid=opp->microvolt&&(!min_uv||!max_uv||min_uv>opp->microvolt||max_uv<opp->microvolt);
		if(!invalid)invalid=!opp->microvolt&&(opp->microvolt_min||opp->microvolt_max);
		if(invalid)EPRET(EINVAL);
		if(!opp->boost)has_nonboost=true;
		for(size_t j=0;j<i;j++)if(config->opps[j].frequency_hz==opp->frequency_hz||config->opps[j].driver_index==opp->driver_index)EPRET(EEXIST);
	}
	if(!has_nonboost)EPRET(EINVAL);
	for(size_t i=0;i<config->cpu_count;i++){
		if(!config->cpus[i]||!of_node_get_fdt(&config->cpus[i]->of))EPRET(EINVAL);
		for(size_t j=0;j<i;j++)if(config->cpus[j]==config->cpus[i])EPRET(EEXIST);
	}
	domain=zalloc(sizeof(*domain));
	if(!domain)EPRET(ENOMEM);
	domain->dev=config->dev;
	domain->ops=config->ops;
	domain->driver_data=config->driver_data;
	domain->boost_enabled=config->boost_enabled;
	domain->icc_count=config->icc_count;
	strlcpy(domain->name,config->name?:"cpufreq",sizeof(domain->name));
	mutex_init(&domain->lock,domain->name);
	if(config->cpu_count>SIZE_MAX/sizeof(*config->cpus)){
		r=EOVERFLOW;
		goto fail;
	}
	domain->cpus=memdup(config->cpus,config->cpu_count*sizeof(*config->cpus));
	if(!domain->cpus){
		r=ENOMEM;
		goto fail;
	}
	domain->cpu_count=config->cpu_count;
	if((r=cpufreq_copy_opps(domain,config))!=0)goto fail;
	if((r=cpufreq_firmware_limit(domain))!=0)goto fail;
	domain->hw_limit=domain->opp_count-1;
	memzero(&domain->consumer,sizeof(domain->consumer));
	strlcpy(domain->consumer.id,domain->name,sizeof(domain->consumer.id));
	domain->consumer.of=domain->cpus[0]->of;
	domain->consumer.status=DEVICE_STARTED;
	spinlock_init(&domain->consumer.lock);
	spinlock_init(&domain->consumer.tx_lock);
	if(domain->icc_count){
		domain->paths=zalloc(domain->icc_count*sizeof(*domain->paths));
		domain->current_peak=zalloc(domain->icc_count*sizeof(*domain->current_peak));
		if(!domain->paths||!domain->current_peak){
			r=ENOMEM;
			goto fail;
		}
		for(size_t i=0;i<domain->icc_count;i++){
			domain->paths[i]=icc_get_index(&domain->consumer,(unsigned)i);
			if(!domain->paths[i]){
				r=errno?:EPROBE_DEFER;
				goto fail;
			}
		}
	}
	if((r=domain->ops->get_driver_index(domain,&driver_index))!=0)goto fail;
	current=cpufreq_driver_opp(domain,driver_index);
	if(domain->icc_count&&(r=cpufreq_vote(domain,domain->opps[current].peak_kbps,domain->current_peak))!=0)goto fail;
	if(domain->icc_count)memcpy(domain->current_peak,domain->opps[current].peak_kbps,domain->icc_count*sizeof(*domain->current_peak));
	domain->current_driver_index=driver_index;
	domain->current_opp=current;
	domain->requested_opp=current;
	if(current>domain->firmware_limit&&
		(r=cpufreq_set_opp_locked(domain,domain->firmware_limit))!=0)goto fail;
	irq_flags=spinlock_lock_irqsave(&cpufreq_lock);
	for(other=cpufreq_domains;other;other=other->next)
		for(size_t i=0;i<config->cpu_count;i++)
			for(size_t j=0;j<other->cpu_count;j++)if(config->cpus[i]==other->cpus[j]){
				spinlock_unlock_irqrestore(&cpufreq_lock,irq_flags);
				r=EEXIST;
				goto fail;
			}
	domain->next=cpufreq_domains;
	cpufreq_domains=domain;
	domain->registered=true;
	spinlock_unlock_irqrestore(&cpufreq_lock,irq_flags);
	if((r=cpufreq_policy_init(domain))!=0){
		(void)cpufreq_domain_unregister(domain);
		SETERR(r);
		return NULL;
	}
	return domain;
fail:
	cpufreq_domain_free(domain);
	SETERR(r);
	return NULL;
}

int cpufreq_domain_unregister(cpufreq_domain*domain){
	cpufreq_domain**at;
	uintn_t irq_flags;
	int r;
	if(unlikely(!domain))return EINVAL;
	if((r=cpufreq_policy_exit(domain))!=0)return r;
	mutex_lock_uninterruptible(&domain->lock);
	irq_flags=spinlock_lock_irqsave(&cpufreq_lock);
	for(at=&cpufreq_domains;*at&&*at!=domain;at=&(*at)->next);
	if(!*at){
		spinlock_unlock_irqrestore(&cpufreq_lock,irq_flags);
		mutex_unlock(&domain->lock);
		return ENOENT;
	}
	domain->registered=false;
	domain->unregistering=true;
	*at=domain->next;
	domain->next=NULL;
	spinlock_unlock_irqrestore(&cpufreq_lock,irq_flags);
	mutex_unlock(&domain->lock);
	while(__atomic_load_n(&domain->cpu_users,__ATOMIC_ACQUIRE))cpu_relax();
	(void)mutex_lock_uninterruptible(&domain->lock);
	mutex_unlock(&domain->lock);
	cpufreq_domain_free(domain);
	return 0;
}

void*cpufreq_domain_driver_data(cpufreq_domain*domain){
	return domain?domain->driver_data:NULL;
}

size_t cpufreq_domain_opp_count(const cpufreq_domain*domain){
	return domain?domain->opp_count:0;
}

const cpufreq_opp*cpufreq_domain_get_opp(const cpufreq_domain*domain,size_t index){
	return domain&&index<domain->opp_count?&domain->opps[index]:NULL;
}

int cpufreq_domain_get_rate(cpufreq_domain*domain,uint64_t*rate_hz){
	unsigned driver_index;
	size_t current;
	int r;
	if(rate_hz)*rate_hz=0;
	if(unlikely(!domain||!rate_hz))return EINVAL;
	if((r=mutex_lock(&domain->lock))!=0)return r;
	if(!domain->registered||domain->unregistering){
		r=ENODEV;
		goto out;
	}
	if(domain->ops->read_rate){
		r=domain->ops->read_rate(domain,rate_hz);
		if(!r&&*rate_hz)goto out;
		if(r!=ENOTSUP)goto out;
	}
	if((r=domain->ops->get_driver_index(domain,&driver_index))!=0)goto out;
	current=cpufreq_driver_opp(domain,driver_index);
	*rate_hz=domain->opps[current].frequency_hz;
	domain->current_driver_index=driver_index;
	domain->current_opp=current;
	r=0;
out:
	if(!r&&*rate_hz){
		domain->policy.cur=*rate_hz;
		cpufreq_policy_publish(domain);
	}
	mutex_unlock(&domain->lock);
	return r;
}

int64_t cpufreq_domain_round_rate(cpufreq_domain*domain,uint64_t rate_hz){
	size_t target;
	int r;
	if(unlikely(!domain))return -EINVAL;
	if((r=mutex_lock(&domain->lock))!=0)return -r;
	if(!domain->registered||domain->unregistering){
		r=ENODEV;
		goto fail;
	}
	target=cpufreq_nearest_opp(domain,rate_hz);
	if(target==SIZE_MAX){
		r=ERANGE;
		goto fail;
	}
	rate_hz=domain->opps[target].frequency_hz;
	mutex_unlock(&domain->lock);
	return (int64_t)rate_hz;
fail:
	mutex_unlock(&domain->lock);
	return -r;
}

int cpufreq_domain_set_opp(cpufreq_domain*domain,size_t index){
	int r;
	if(unlikely(!domain))return EINVAL;
	if(dvfs_in_atomic())return EWOULDBLOCK;
	if((r=mutex_lock(&domain->lock))!=0)return r;
	if(!domain->registered||domain->unregistering||!domain->policy_live)r=ENODEV;
	else if(index>=domain->opp_count)r=ERANGE;
	else if(domain->opps[index].boost&&!domain->boost_enabled)r=EPERM;
	else if(domain->opps[index].frequency_hz<domain->policy.min||
		domain->opps[index].frequency_hz>domain->policy.max)r=ERANGE;
	else r=cpufreq_set_opp_locked(domain,index);
	if(!r)cpufreq_policy_publish(domain);
	mutex_unlock(&domain->lock);
	return r;
}

int cpufreq_domain_set_rate(cpufreq_domain*domain,uint64_t rate_hz){
	size_t target;
	int r;
	if(unlikely(!domain))return EINVAL;
	if(dvfs_in_atomic())return EWOULDBLOCK;
	if((r=mutex_lock(&domain->lock))!=0)return r;
	if(!domain->registered||domain->unregistering||!domain->policy_live){
		r=ENODEV;
		goto out;
	}
	target=cpufreq_nearest_opp(domain,rate_hz);
	r=target==SIZE_MAX?ERANGE:cpufreq_set_opp_locked(domain,target);
	if(!r)cpufreq_policy_publish(domain);
out:
	mutex_unlock(&domain->lock);
	return r;
}

int cpufreq_domain_enable_boost(cpufreq_domain*domain,bool enable){
	int r=0;
	if(unlikely(!domain))return EINVAL;
	if(dvfs_in_atomic())return EWOULDBLOCK;
	if((r=mutex_lock(&domain->lock))!=0)return r;
	if(!domain->registered||domain->unregistering||!domain->policy_live){
		r=ENODEV;
		goto out;
	}
	if(enable==domain->boost_enabled)goto out;
	domain->boost_enabled=enable;
	r=cpufreq_policy_recompute(domain);
	if(!r)r=domain->policy.governor->limits(&domain->policy);
	if(r){
		domain->boost_enabled=!enable;
		(void)cpufreq_policy_recompute(domain);
	}
	cpufreq_policy_publish(domain);
	if(!r)(void)dvfs_interface_refresh(&domain->bus,DVFS_OPPS);
out:
	mutex_unlock(&domain->lock);
	return r;
}

cpufreq_domain*cpufreq_domain_acquire_cpu(cpu*processor){
	cpufreq_domain*domain;
	uintn_t irq_flags;
	if(!processor){
		SETERR(EINVAL);
		return NULL;
	}
	irq_flags=spinlock_lock_irqsave(&cpufreq_lock);
	for(domain=cpufreq_domains;domain;domain=domain->next){
		for(size_t i=0;i<domain->cpu_count;i++)if(domain->cpus[i]==processor)goto found;
	}
found:
	if(domain&&domain->registered&&!domain->unregistering&&
		__atomic_load_n(&domain->policy_live,__ATOMIC_ACQUIRE))
		__atomic_add_fetch(&domain->cpu_users,1U,__ATOMIC_ACQUIRE);
	else domain=NULL;
	spinlock_unlock_irqrestore(&cpufreq_lock,irq_flags);
	if(!domain)errno=ENODEV;
	return domain;
}

void cpufreq_domain_release_cpu(cpufreq_domain*domain){
	if(domain)__atomic_sub_fetch(&domain->cpu_users,1U,__ATOMIC_RELEASE);
}

void cpufreq_domain_sync_cpu(cpufreq_domain*domain){
	uintn_t flags=spinlock_lock_irqsave(&cpufreq_lock);
	/* policy_live is already false; finish readers that could queue work. */
	spinlock_unlock_irqrestore(&cpufreq_lock,flags);
	while(__atomic_load_n(&domain->cpu_users,__ATOMIC_ACQUIRE))cpu_relax();
}

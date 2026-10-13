/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Clock, regulator and generic CPU frequency-domain integration. */

#define TAG "cpufreq-dt"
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
#include<platform.h>
#include"cpufreq-dt.h"
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>

static const cpufreq_opp*cpufreq_dt_find_opp(cpufreq_dt_domain*domain,unsigned index){
	if(!domain)return NULL;
	for(size_t i=0;i<domain->opp_count;i++)if(domain->opps[i].driver_index==index)return &domain->opps[i];
	return NULL;
}

static const cpufreq_opp*cpufreq_dt_nearest_opp(cpufreq_dt_domain*domain,uint64_t rate){
	const cpufreq_opp*nearest=NULL;
	uint64_t difference=UINT64_MAX;
	if(!domain)return NULL;
	for(size_t i=0;i<domain->opp_count;i++){
		const cpufreq_opp*opp=&domain->opps[i];
		uint64_t current=opp->frequency_hz>rate?opp->frequency_hz-rate:rate-opp->frequency_hz;
		if(current<difference||(current==difference&&nearest&&opp->frequency_hz<nearest->frequency_hz)){
			nearest=opp;
			difference=current;
		}
	}
	return nearest;
}

static int cpufreq_dt_get_driver_index(cpufreq_domain*frequency,unsigned*index){
	cpufreq_dt_domain*domain=cpufreq_domain_driver_data(frequency);
	const cpufreq_opp*opp;
	uint64_t rate;
	if(unlikely(!domain||!domain->clock||!index))return EINVAL;
	if(!(rate=clk_get_rate(domain->clock)))return errno?:EIO;
	if(!(opp=cpufreq_dt_nearest_opp(domain,rate)))return ENODEV;
	*index=opp->driver_index;
	return 0;
}

static int cpufreq_dt_read_rate(cpufreq_domain*frequency,uint64_t*rate_hz){
	cpufreq_dt_domain*domain=cpufreq_domain_driver_data(frequency);
	if(unlikely(!domain||!domain->clock||!rate_hz))return EINVAL;
	if(!(*rate_hz=clk_get_rate(domain->clock)))return errno?:EIO;
	return 0;
}

static int cpufreq_dt_set_voltage(cpufreq_dt_domain*domain,const cpufreq_opp*opp){
	uint32_t max_uv;
	if(!domain->supply||!opp->microvolt)return 0;
	max_uv=opp->microvolt_max?:opp->microvolt;
	if(opp->microvolt>INT_MAX||max_uv>INT_MAX)return ERANGE;
	return regulator_set_voltage(domain->supply,(int)opp->microvolt,(int)max_uv);
}

static void cpufreq_dt_warn_rollback(cpufreq_dt_domain*domain,const char*resource,int error){
	if(error)dev_warn(domain->owner->dev,"CPU%"FMT_UN" %s rollback failed: %s",domain->cpus[0]->index,resource,strerror(error));
}

static int cpufreq_dt_set_driver_index(cpufreq_domain*frequency,unsigned index){
	cpufreq_dt_domain*domain=cpufreq_domain_driver_data(frequency);
	const cpufreq_opp*target,*old_opp;
	uint64_t old_rate,actual;
	int64_t rounded;
	int old_uv=0,r,rollback;
	bool scale_up;
	if(unlikely(!domain||!domain->clock||!(target=cpufreq_dt_find_opp(domain,index))))return EINVAL;
	if(!(old_rate=clk_get_rate(domain->clock)))return errno?:EIO;
	if((rounded=clk_round_rate(domain->clock,target->frequency_hz))<0)return (int)-rounded;
	if((uint64_t)rounded!=target->frequency_hz)return ERANGE;
	old_opp=cpufreq_dt_nearest_opp(domain,old_rate);
	if(unlikely(!old_opp))return ENODEV;
	if(domain->supply){
		old_uv=regulator_get_voltage(domain->supply);
		if(old_uv<=0)return old_uv<0?-old_uv:(errno?:EIO);
	}
	scale_up=target->frequency_hz>old_rate;
	if(scale_up&&(r=cpufreq_dt_set_voltage(domain,target))!=0)return r;
	if((r=clk_set_rate(domain->clock,target->frequency_hz))==0){
		actual=clk_get_rate(domain->clock);
		if(actual!=target->frequency_hz)r=actual?EIO:(errno?:EIO);
	}
	if(r){
		rollback=clk_set_rate(domain->clock,old_rate);
		cpufreq_dt_warn_rollback(domain,"clock",rollback);
		if(scale_up&&domain->supply){
			rollback=regulator_set_voltage(domain->supply,old_uv,old_uv);
			cpufreq_dt_warn_rollback(domain,"voltage",rollback);
		}
		return r;
	}
	if(!scale_up&&(r=cpufreq_dt_set_voltage(domain,target))!=0){
		if(domain->supply){
			rollback=regulator_set_voltage(domain->supply,old_uv,old_uv);
			cpufreq_dt_warn_rollback(domain,"voltage",rollback);
			if(rollback)return r;
		}
		rollback=clk_set_rate(domain->clock,old_rate);
		cpufreq_dt_warn_rollback(domain,"clock",rollback);
		return r;
	}
	return 0;
}

static const cpufreq_domain_ops cpufreq_dt_ops={
	.get_driver_index=cpufreq_dt_get_driver_index,
	.set_driver_index=cpufreq_dt_set_driver_index,
	.read_rate=cpufreq_dt_read_rate,
};

static const char*cpufreq_dt_supply_name(cpufreq_dt_domain*domain){
	cpu*processor=domain->cpus[0];
	fdt tree=of_node_get_fdt(&processor->of);
	if(processor->index==0&&fdt_getprop(tree,processor->of.node,"cpu0-supply",NULL))return "cpu0";
	if(fdt_getprop(tree,processor->of.node,"cpu-supply",NULL))return "cpu";
	return NULL;
}

static int cpufreq_dt_validate_opps(cpufreq_dt_domain*domain){
	int64_t rounded;
	bool missing_voltage=false;
	for(size_t i=0;i<domain->opp_count;i++){
		cpufreq_opp*opp=&domain->opps[i];
		if((rounded=clk_round_rate(domain->clock,opp->frequency_hz))<0)return (int)-rounded;
		if((uint64_t)rounded!=opp->frequency_hz)return ERANGE;
		if(domain->supply&&!opp->microvolt)missing_voltage=true;
		domain->transition_latency_ns=MAX(domain->transition_latency_ns,opp->clock_latency_ns);
		if(opp->suspend&&opp->frequency_hz>domain->suspend_rate_hz)domain->suspend_rate_hz=opp->frequency_hz;
	}
	return missing_voltage?EINVAL:0;
}

int cpufreq_dt_domain_init(cpufreq_dt_domain*domain,size_t index){
	cpufreq_domain_config config;
	cpufreq_opp_parse_config parse_config={0};
	char property_name[24];
	uint32_t supported_hw=0;
	const char*supply_name;
	int r;
	memzero(&domain->consumer,sizeof(domain->consumer));
	snprintf(domain->consumer.id,sizeof(domain->consumer.id),"cpufreq-dt-%zu",index);
	domain->consumer.of=domain->cpus[0]->of;
	domain->consumer.status=DEVICE_STARTED;
	spinlock_init(&domain->consumer.lock);
	spinlock_init(&domain->consumer.tx_lock);
	if(!(domain->clock=clk_get_index(&domain->consumer,0)))return errno?:EPROBE_DEFER;
	if((supply_name=cpufreq_dt_supply_name(domain))&&!(domain->supply=regulator_get(&domain->consumer,supply_name)))return errno?:EPROBE_DEFER;
	if((r=cpufreq_dt_opp_config(domain,&parse_config,&supported_hw,property_name,sizeof(property_name)))!=0)return r;
	if((r=cpufreq_opp_table_parse_v2_config(
		domain->cpus[0],parse_config.supported_hw?&parse_config:NULL,&domain->opps,&domain->opp_count,&domain->icc_count
	))!=0)return r;
	if((r=cpufreq_dt_validate_opps(domain))!=0)return r;
	config=(cpufreq_domain_config){
		.name=domain->consumer.id,
		.dev=domain->owner->dev,
		.cpus=domain->cpus,
		.cpu_count=domain->cpu_count,
		.opps=domain->opps,
		.opp_count=domain->opp_count,
		.icc_count=domain->icc_count,
		.ops=&cpufreq_dt_ops,
		.driver_data=domain,
		.boost_enabled=false,
	};
	domain->frequency_domain=cpufreq_domain_register(&config);
	return domain->frequency_domain?0:(errno?:EIO);
}

int cpufreq_dt_unregister_domains(cpufreq_dt*owner){
	int r;
	if(!owner||!owner->domains)return 0;
	for(size_t i=owner->domain_count;i--;){
		cpufreq_dt_domain*domain=&owner->domains[i];
		if(!domain->frequency_domain)continue;
		if((r=cpufreq_domain_unregister(domain->frequency_domain))!=0)return r;
		domain->frequency_domain=NULL;
	}
	return 0;
}

void cpufreq_dt_release(cpufreq_dt*owner){
	bool retained=false;
	if(!owner)return;
	if(owner->domains)for(size_t i=owner->domain_count;i--;){
		cpufreq_dt_domain*domain=&owner->domains[i];
		if(domain->frequency_domain){
			retained=true;
			continue;
		}
		cpufreq_opp_table_free(domain->opps,domain->opp_count);
		domain->opps=NULL;
		domain->opp_count=0;
		regulator_put(domain->supply);
		domain->supply=NULL;
		clk_put(domain->clock);
		domain->clock=NULL;
		free(domain->cpus);
		domain->cpus=NULL;
		domain->cpu_count=0;
	}
	if(retained)return;
	free(owner->domains);
	owner->domains=NULL;
	owner->domain_count=0;
}

/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm CPUFREQ HW/EPSS driver, adapted from Linux mainline. */

#define TAG "qcom-cpufreq-hw"
#include "qcom-cpufreq-hw.h"
#include<kernel/core/of.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>

const qcom_cpufreq_soc_data qcom_cpufreq_v1={
	.reg_enable=0x000U,
	.reg_dcvs_ctrl=0x0bcU,
	.reg_freq_lut=0x110U,
	.reg_volt_lut=0x114U,
	.reg_current_vote=0x704U,
	.reg_perf_state=0x920U,
	.lut_row_size=32U,
};

const qcom_cpufreq_soc_data qcom_cpufreq_osm_v2={
	.reg_enable=0x000U,.reg_dcvs_ctrl=0x0bcU,
	.reg_freq_lut=0x110U,.reg_volt_lut=0x114U,
	.reg_current_vote=0x704U,.reg_perf_state=0x920U,
	.lut_row_size=32U,.downstream=true,
	.lmh_clear_phys={0x17d78808,0x17d70808},
};

const qcom_cpufreq_soc_data qcom_cpufreq_epss={
	.reg_enable=0x000U,
	.reg_domain_state=0x020U,
	.reg_dcvs_ctrl=0x0b0U,
	.reg_freq_lut=0x100U,
	.reg_volt_lut=0x200U,
	.reg_intr_clr=0x308U,
	.reg_perf_state=0x320U,
	.lut_row_size=4U,
};

static int qcom_cpufreq_get_driver_index(cpufreq_domain*frequency,unsigned*index){
	qcom_cpufreq_domain*domain=cpufreq_domain_driver_data(frequency);
	uint32_t value;
	if(unlikely(!domain||!domain->enabled||!index))return EINVAL;
	value=mmio_read32(domain->base+domain->owner->soc->reg_perf_state);
	*index=MIN(value,QCOM_CPUFREQ_LUT_MAX_ENTRIES-1U);
	return 0;
}

static int qcom_cpufreq_set_driver_index(cpufreq_domain*frequency,unsigned index){
	qcom_cpufreq_domain*domain=cpufreq_domain_driver_data(frequency);
	uint32_t offset;
	size_t votes;
	if(unlikely(!domain||!domain->enabled||index>=QCOM_CPUFREQ_LUT_MAX_ENTRIES||!domain->lut[index].selectable))return EINVAL;
	votes=domain->per_core_dcvs?domain->cpu_count:1U;
	for(size_t i=0;i<votes;i++){
		offset=domain->owner->soc->reg_perf_state+(uint32_t)i*4U;
		mmio_write32(domain->base+offset,index);
	}
	mem_barrier();
	return 0;
}

static uint64_t qcom_cpufreq_throttled_rate(qcom_cpufreq_domain*domain){
	const qcom_cpufreq_soc_data*soc=domain->owner->soc;
	uint32_t value,mask;
	if(soc->reg_current_vote)
		value=mmio_read32(domain->base+soc->reg_current_vote),mask=0x3ffU;
	else value=mmio_read32(domain->base+soc->reg_domain_state),mask=0xffU;
	return (uint64_t)(value&mask)*domain->owner->xo_rate;
}

static int qcom_cpufreq_read_rate(cpufreq_domain*frequency,uint64_t*rate_hz){
	qcom_cpufreq_domain*domain=cpufreq_domain_driver_data(frequency);
	unsigned index;
	int r;
	if(unlikely(!domain||!rate_hz))return EINVAL;
	if(!domain->irq_registered&&!domain->owner->soc->downstream)return ENOTSUP;
	if((r=qcom_cpufreq_get_driver_index(frequency,&index))!=0)return r;
	/* LMH votes limit the selected LUT rate. */
	*rate_hz=MIN(qcom_cpufreq_throttled_rate(domain),domain->lut[index].frequency_hz);
	return *rate_hz?0:EIO;
}

const cpufreq_domain_ops qcom_cpufreq_domain_ops={
	.get_driver_index=qcom_cpufreq_get_driver_index,
	.set_driver_index=qcom_cpufreq_set_driver_index,
	.fast_switch=qcom_cpufreq_set_driver_index,
	.read_rate=qcom_cpufreq_read_rate,
};

static uint64_t qcom_cpufreq_clock_recalc(clk_hw*hw,uint64_t parent_rate){
	qcom_cpufreq_domain*domain=hw?hw->private:NULL;
	uint64_t rate=0;
	uint32_t index;
	(void)parent_rate;
	if(!domain||!domain->enabled)return 0;
	if(domain->frequency_domain&&cpufreq_domain_get_rate(domain->frequency_domain,&rate)==0)return rate;
	index=mmio_read32(domain->base+domain->owner->soc->reg_perf_state);
	index=MIN(index,QCOM_CPUFREQ_LUT_MAX_ENTRIES-1U);
	return domain->lut[index].frequency_hz;
}

static int64_t qcom_cpufreq_clock_round(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	qcom_cpufreq_domain*domain=hw?hw->private:NULL;
	(void)parent_rate;
	if(!domain||!domain->frequency_domain)return -ENODEV;
	return cpufreq_domain_round_rate(domain->frequency_domain,rate);
}

static int qcom_cpufreq_clock_set(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	qcom_cpufreq_domain*domain=hw?hw->private:NULL;
	(void)parent_rate;
	if(!domain||!domain->frequency_domain)return ENODEV;
	return cpufreq_domain_set_rate(domain->frequency_domain,rate);
}

const clk_ops qcom_cpufreq_clock_ops={
	.recalc_rate=qcom_cpufreq_clock_recalc,
	.round_rate=qcom_cpufreq_clock_round,
	.set_rate=qcom_cpufreq_clock_set,
};

int qcom_cpufreq_resource_required(qcom_cpufreq_domain*domain){
	const qcom_cpufreq_soc_data*soc=domain->owner->soc;
	uint64_t required=0,offset;
	size_t votes=MAX(domain->cpu_count,1U);
	offset=(uint64_t)soc->reg_freq_lut+(QCOM_CPUFREQ_LUT_MAX_ENTRIES-1U)*soc->lut_row_size;
	required=MAX(required,offset+sizeof(uint32_t));
	offset=(uint64_t)soc->reg_volt_lut+(QCOM_CPUFREQ_LUT_MAX_ENTRIES-1U)*soc->lut_row_size;
	required=MAX(required,offset+sizeof(uint32_t));
	required=MAX(required,(uint64_t)soc->reg_enable+sizeof(uint32_t));
	required=MAX(required,(uint64_t)soc->reg_dcvs_ctrl+sizeof(uint32_t));
	offset=(uint64_t)soc->reg_perf_state+(votes-1U)*sizeof(uint32_t);
	required=MAX(required,offset+sizeof(uint32_t));
	if(soc->reg_domain_state)required=MAX(required,(uint64_t)soc->reg_domain_state+sizeof(uint32_t));
	if(soc->reg_intr_clr)required=MAX(required,(uint64_t)soc->reg_intr_clr+sizeof(uint32_t));
	if(soc->reg_current_vote)required=MAX(required,(uint64_t)soc->reg_current_vote+sizeof(uint32_t));
	return domain->length>=required?0:ERANGE;
}

int qcom_cpufreq_read_lut(qcom_cpufreq_domain*domain){
	qcom_cpufreq_hw*owner=domain->owner;
	const qcom_cpufreq_soc_data*soc=owner->soc;
	uint64_t previous=0;
	size_t end=QCOM_CPUFREQ_LUT_MAX_ENTRIES;
	domain->lut_count=domain->selectable_count=0;
	for(size_t i=0;i<QCOM_CPUFREQ_LUT_MAX_ENTRIES;i++){
		qcom_cpufreq_lut_entry*entry=&domain->lut[i];
		entry->raw_frequency=mmio_read32(domain->base+soc->reg_freq_lut+(uint32_t)i*soc->lut_row_size);
		entry->raw_voltage=mmio_read32(domain->base+soc->reg_volt_lut+(uint32_t)i*soc->lut_row_size);
		entry->source=(entry->raw_frequency>>QCOM_CPUFREQ_LUT_SRC_SHIFT)&QCOM_CPUFREQ_LUT_SRC_MASK;
		entry->lval=entry->raw_frequency&QCOM_CPUFREQ_LUT_L_VAL_MASK;
		entry->core_count=(entry->raw_frequency>>QCOM_CPUFREQ_LUT_CORE_SHIFT)&QCOM_CPUFREQ_LUT_CORE_MASK;
		entry->microvolt=(entry->raw_voltage&QCOM_CPUFREQ_LUT_VOLT_MASK)*1000U;
		if(entry->source){
			if(entry->lval&&owner->xo_rate>UINT64_MAX/entry->lval)
				return EOVERFLOW;
			entry->frequency_hz=owner->xo_rate*entry->lval;
		}else entry->frequency_hz=owner->alternate_rate;
	}
	for(size_t i=0;i<QCOM_CPUFREQ_LUT_MAX_ENTRIES;i++){
		qcom_cpufreq_lut_entry*entry=&domain->lut[i];
		if(i&&entry->frequency_hz==previous){
			qcom_cpufreq_lut_entry*boost=&domain->lut[i-1];
			end=i;
			if(!boost->selectable&&boost->core_count==QCOM_CPUFREQ_LUT_TURBO_IND){
				boost->selectable=true;
				boost->boost=true;
				boost->microvolt=entry->microvolt;
			}
			break;
		}
		if(entry->frequency_hz&&entry->core_count!=QCOM_CPUFREQ_LUT_TURBO_IND)
			entry->selectable=true;
		previous=entry->frequency_hz;
	}
	domain->lut_count=end;
	for(size_t i=0;i<end;i++)if(domain->lut[i].selectable)
		domain->selectable_count++;
	return domain->selectable_count?0:ENODEV;
}

static const cpufreq_opp*qcom_cpufreq_find_dt_opp(const cpufreq_opp*opps,size_t count,uint64_t frequency_hz){
	for(size_t i=0;i<count;i++)if(opps[i].frequency_hz==frequency_hz)
		return &opps[i];
	return NULL;
}

int qcom_cpufreq_build_opps(qcom_cpufreq_domain*domain,cpufreq_opp**out,size_t*out_count,size_t*out_icc_count){
	cpufreq_opp*dt_opps=NULL,*opps=NULL;
	const cpufreq_opp*dt_opp;
	size_t dt_count=0,icc_count=0,count=0;
	int r;
	bool has_dt=true,has_nonboost=false;
	*out=NULL;
	*out_count=0;
	*out_icc_count=0;
	r=cpufreq_opp_table_parse_v2(domain->cpus[0],&dt_opps,&dt_count,&icc_count);
	if(r==ENODEV){
		has_dt=false;
		r=0;
		icc_count=0;
	}
	if(r)return r;
	if(domain->selectable_count>SIZE_MAX/sizeof(*opps)){
		r=ENOMEM;
		goto fail;
	}
	opps=zalloc(domain->selectable_count*sizeof(*opps));
	if(!opps){
		r=ENOMEM;
		goto fail;
	}
	for(size_t i=0;i<domain->lut_count;i++){
		qcom_cpufreq_lut_entry*entry=&domain->lut[i];
		cpufreq_opp*opp;
		if(!entry->selectable)continue;
		dt_opp=has_dt?qcom_cpufreq_find_dt_opp(dt_opps,dt_count,entry->frequency_hz):NULL;
		if(has_dt&&!dt_opp){
			dev_warn(
				domain->owner->dev,
				"domain clock %s: LUT rate %"FMT_U64
				" has no device-tree OPP",
				domain->clock_name,
				entry->frequency_hz
			);
			continue;
		}
		opp=&opps[count++];
		opp->frequency_hz=entry->frequency_hz;
		opp->microvolt=entry->microvolt;
		opp->driver_index=(unsigned)i;
		opp->boost=entry->boost||(dt_opp&&dt_opp->boost);
		if(dt_opp){
			opp->clock_latency_ns=dt_opp->clock_latency_ns;
			opp->suspend=dt_opp->suspend;
		}
		opp->peak_count=icc_count;
		if(!opp->boost)has_nonboost=true;
		if(icc_count){
			opp->peak_kbps=memdup(dt_opp->peak_kbps,icc_count*sizeof(*opp->peak_kbps));
			if(!opp->peak_kbps){
				r=ENOMEM;
				goto fail;
			}
		}
	}
	if(!count||!has_nonboost){
		r=ENODEV;
		goto fail;
	}
	*out=opps;
	*out_count=count;
	*out_icc_count=icc_count;
	cpufreq_opp_table_free(dt_opps,dt_count);
	return 0;
fail:
	cpufreq_opp_table_free(opps,domain->selectable_count);
	cpufreq_opp_table_free(dt_opps,dt_count);
	return r;
}

static int qcom_cpufreq_cpu_domain(qcom_cpufreq_hw*owner,cpu*processor,of_phandle_args*args){
	int r;
	if(!owner->soc->downstream)
		return of_parse_phandle_with_args(&processor->of,"qcom,freq-domain","#freq-domain-cells",0,args);
	if((r=of_parse_phandle_with_fixed_args(&processor->of,"qcom,lmh-dcvs",0,0,args))!=0)return r;
	fdt tree=of_node_get_fdt(&args->node);
	uint32_t affinity;
	if(of_read_u32(&args->node,"qcom,affinity",&affinity)||affinity>1)return EINVAL;
	args->node.node=of_parent_offset(tree,args->node.node);
	args->args_count=1;
	args->args[0]=affinity+1U;
	return 0;
}

int qcom_cpufreq_collect_cpus(qcom_cpufreq_hw*owner){
	size_t counts[QCOM_CPUFREQ_MAX_DOMAINS]={0};
	size_t used[QCOM_CPUFREQ_MAX_DOMAINS]={0};
	of_phandle_args args;
	fdt tree=of_node_get_fdt(&owner->dev->of);
	int r;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(!processor||!of_node_get_fdt(&processor->of))continue;
		r=qcom_cpufreq_cpu_domain(owner,processor,&args);
		if(r==ENOENT||r==ENODEV)continue;
		if(r)return r;
		if(of_node_get_fdt(&args.node)!=tree||args.node.node!=owner->dev->of.node)
			continue;
		if(args.args_count!=1||args.args[0]>=owner->domain_count)return EINVAL;
		counts[args.args[0]]++;
	}
	for(size_t i=0;i<owner->domain_count;i++)if(counts[i]){
		owner->domains[i].cpus=zalloc(counts[i]*sizeof(cpu*));
		if(!owner->domains[i].cpus)return ENOMEM;
		owner->domains[i].cpu_count=counts[i];
	}
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		unsigned index;
		if(!processor||!of_node_get_fdt(&processor->of))continue;
		r=qcom_cpufreq_cpu_domain(owner,processor,&args);
		if(r)continue;
		if(
			of_node_get_fdt(&args.node)!=tree||args.node.node!=owner->dev->of.node||
			args.args_count!=1||args.args[0]>=owner->domain_count
		)continue;
		index=args.args[0];
		owner->domains[index].cpus[used[index]++]=processor;
	}
	return 0;
}

int qcom_cpufreq_validate_shared_opps(qcom_cpufreq_domain*domain){
	of_phandle_args first,current;
	bool first_present;
	int r;
	r=of_parse_phandle_with_fixed_args(&domain->cpus[0]->of,"operating-points-v2",0,0,&first);
	first_present=r==0;
	if(r&&r!=ENOENT)return r;
	for(size_t i=1;i<domain->cpu_count;i++){
		r=of_parse_phandle_with_fixed_args(&domain->cpus[i]->of,"operating-points-v2",0,0,&current);
		if((r==0)!=first_present)return EINVAL;
		if(r&&r!=ENOENT)return r;
		if(!r&&(of_node_get_fdt(&current.node)!=of_node_get_fdt(&first.node)||current.node.node!=first.node.node))return EINVAL;
	}
	return 0;
}

int qcom_cpufreq_lmh_poll_once(qcom_cpufreq_domain*domain,bool*recovered){
	uint64_t requested,rate=qcom_cpufreq_throttled_rate(domain);
	int r;
	*recovered=false;
	if((r=cpufreq_domain_get_requested_rate(domain->frequency_domain,&requested))!=0)return r;
	domain->last_throttled_rate=rate;
	*recovered=rate>=requested;
	return cpufreq_domain_set_hw_limit(domain->frequency_domain,*recovered?0:MAX(rate,1ULL));
}

static void qcom_cpufreq_lmh_poll(work_struct*work){
	qcom_cpufreq_domain*domain=container_of(to_delayed_work(work),qcom_cpufreq_domain,throttle);
	bool recovered;
	if(__atomic_load_n(&domain->stopping,__ATOMIC_ACQUIRE))return;
	int r=qcom_cpufreq_lmh_poll_once(domain,&recovered);
	if(!r&&recovered){
		if(domain->clear_reg)mmio_write32(domain->clear_reg,0xff);
		else if(domain->owner->soc->reg_intr_clr)
			mmio_write32(domain->base+domain->owner->soc->reg_intr_clr,QCOM_CPUFREQ_GT_IRQ_STATUS);
		mem_barrier();
		if(!__atomic_load_n(&domain->stopping,__ATOMIC_ACQUIRE))irq_enable(domain->irq);
	}else if(!__atomic_load_n(&domain->stopping,__ATOMIC_ACQUIRE))
		mod_delayed_work(system_highpri_wq,&domain->throttle,10);
}

static bool qcom_cpufreq_lmh_irq(unsigned irq,void*arg){
	qcom_cpufreq_domain*domain=arg;
	if(!domain||!domain->enabled)return false;
	irq_disable(irq);
	if(!__atomic_load_n(&domain->stopping,__ATOMIC_ACQUIRE))
		mod_delayed_work(system_highpri_wq,&domain->throttle,0);
	return true;
}

static bool qcom_cpufreq_has_irqs(qcom_cpufreq_hw*owner){
	fdt tree=of_node_get_fdt(&owner->dev->of);
	return tree&&(fdt_getprop(tree,owner->dev->of.node,"interrupts",NULL)||fdt_getprop(tree,owner->dev->of.node,"interrupts-extended",NULL));
}

int qcom_cpufreq_register_irq(qcom_cpufreq_domain*domain,unsigned index){
	of_node node=domain->owner->dev->of;
	irq_type type;
	int r;
	if(!domain->frequency_domain)return 0;
	INIT_DELAYED_WORK(&domain->throttle,qcom_cpufreq_lmh_poll);
	if(domain->owner->soc->downstream){
		of_phandle_args args;
		uint32_t affinity;
		if((r=of_parse_phandle_with_fixed_args(&domain->cpus[0]->of,"qcom,lmh-dcvs",0,0,&args))!=0)return r;
		node=args.node;
		if(of_read_u32(&node,"qcom,affinity",&affinity)||affinity>=2)return EINVAL;
		uint64_t physical=domain->owner->soc->lmh_clear_phys[affinity];
		if(!physical)return ENOTSUP;
		memory_map_flags flags={.num=MEM_FLAG_RW};
		domain->clear_mapping=vmap_phys(physical&~(PAGE_SIZE-1ULL),PAGE_SIZE,MEM_MMIO,flags);
		if(!domain->clear_mapping)return errno?:ENOMEM;
		domain->clear_reg=(uint8_t*)domain->clear_mapping+(physical&(PAGE_SIZE-1U));
		index=0;
	}else if(!qcom_cpufreq_has_irqs(domain->owner))return 0;
	r=of_irq_get(&node,(int)index,&domain->irq,&type);
	if(r==ENOENT)return 0;
	if(r)return r;
	snprintf(domain->irq_name,sizeof(domain->irq_name),"dcvsh-irq-%u",index);
	if((r=irq_register(domain->irq,qcom_cpufreq_lmh_irq,domain,domain->irq_name))!=0)return r;
	domain->irq_registered=true;
	if((r=irq_set_type(domain->irq,type))!=0){
		(void)irq_unregister_handler(domain->irq,qcom_cpufreq_lmh_irq,domain);
		domain->irq_registered=false;
		return r;
	}
	irq_enable(domain->irq);
	return 0;
}

int qcom_cpufreq_read_clock(device*dev,const char*name,uint64_t*rate){
	clk*clock;
	if(!(clock=clk_get(dev,name)))return errno?:EPROBE_DEFER;
	*rate=clk_get_rate(clock);
	clk_put(clock);
	return *rate?0:EINVAL;
}

void qcom_cpufreq_cleanup(qcom_cpufreq_hw*owner){
	if(!owner)return;
	if(owner->provider_registered){
		(void)clk_provider_unregister(&owner->clock_provider);
		owner->provider_registered=false;
	}
	for(size_t i=owner->domain_count;i--;){
		qcom_cpufreq_domain*domain=&owner->domains[i];
		__atomic_store_n(&domain->stopping,true,__ATOMIC_RELEASE);
		if(domain->irq_registered){
			irq_disable(domain->irq);
			(void)irq_unregister_handler(domain->irq,qcom_cpufreq_lmh_irq,domain);
		}
		domain->irq_registered=false;
		if(domain->throttle.work.func)cancel_delayed_work_sync(&domain->throttle);
		if(domain->clear_mapping){vfree(domain->clear_mapping);domain->clear_mapping=NULL;domain->clear_reg=NULL;}
		if(domain->frequency_domain)
			(void)cpufreq_domain_unregister(domain->frequency_domain);
		domain->frequency_domain=NULL;
		if(domain->clock_registered)(void)clk_hw_unregister(&domain->clock_hw);
		domain->clock_registered=false;
		free(domain->cpus);
		domain->cpus=NULL;
		domain->cpu_count=0;
	}
}

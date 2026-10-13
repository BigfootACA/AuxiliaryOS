#include "rockchip-power-domain.h"

static int rk_read(rk_pmu*pmu,uint32_t reg,uint32_t*value){
	return regmap_read(pmu->map,reg,value);
}

static int rk_write(rk_pmu*pmu,uint32_t reg,uint32_t value){
	return regmap_write(pmu->map,reg,value);
}

static int rk_configure_pd_count(rk_pmu*pmu,uint32_t offset,uint32_t count){
	int r;
	if((r=rk_write(pmu,offset,count))!=0)return r;
	return rk_write(pmu,offset+4,count);
}

static int rk_set_clock_ungate(rk_pd*pd,bool ungate){
	const rk_pd_info*info=pd->info;
	const rk_pmu_info*pi=pd->pmu->info;
	uint32_t value;
	if(!info->clk_ungate_mask||!pi->clk_ungate_offset)return 0;
	value=info->clk_ungate_mask<<16;
	if(ungate)value|=info->clk_ungate_mask;
	return rk_write(pd->pmu,pi->clk_ungate_offset,value);
}

static int rk_poll(rk_pmu*pmu,uint32_t reg,uint32_t mask,uint32_t wanted){
	unsigned spins=RK_PD_POLL_SPINS;
	uint32_t value;
	int r;
	if(!mask)return 0;
	do{
		if((r=rk_read(pmu,reg,&value))!=0)return r;
		if((value&mask)==wanted)return 0;
		cpu_relax();
	}while(--spins);
	return ETIMEDOUT;
}

static int rk_domain_is_on(rk_pd*pd,bool*on){
	const rk_pd_info*info=pd->info;
	const rk_pmu_info*pmu_info=pd->pmu->info;
	uint32_t value;
	int r;
	if(info->repair_mask){
		r=rk_read(pd->pmu,pmu_info->repair_status_offset,&value);
		if(r)return r;
		*on=!!(value&info->repair_mask);
	}else if(info->status_mask){
		r=rk_read(pd->pmu,pmu_info->status_offset,&value);
		if(r)return r;
		*on=!(value&info->status_mask);
	}else if(info->idle_mask){
		r=rk_read(pd->pmu,pmu_info->idle_offset,&value);
		if(r)return r;
		*on=(value&info->idle_mask)!=info->idle_mask;
	}else{
		*on=true;
	}
	return 0;
}

static int rk_domain_mem_is_on(rk_pd*pd,bool*on){
	const rk_pd_info*info=pd->info;
	const rk_pmu_info*pi=pd->pmu->info;
	uint32_t value;
	int r;
	if(!info->mem_status_mask){
		*on=true;
		return 0;
	}
	r=rk_read(pd->pmu,pi->mem_status_offset+info->mem_offset,&value);
	if(r)return r;
	*on=(value&info->mem_status_mask)==0;
	return 0;
}

static int rk_set_idle(rk_pd*pd,bool idle){
	const rk_pd_info*info=pd->info;
	const rk_pmu_info*pi=pd->pmu->info;
	uint32_t value,wanted;
	int r;
	if(!info->req_mask)return 0;
	if(info->req_w_mask){
		value=info->req_w_mask;
		if(idle)value|=info->req_mask;
		r=rk_write(pd->pmu,pi->req_offset+info->req_offset,value);
	}else{
		r=regmap_update_bits(
			pd->pmu->map,pi->req_offset+info->req_offset,
			info->req_mask,idle?info->req_mask:0
		);
	}
	if(r)return r;
	mem_barrier();
	wanted=idle?info->ack_mask:0;
	r=rk_poll(pd->pmu,pi->ack_offset,info->ack_mask,wanted);
	if(r)return r;
	wanted=idle?info->idle_mask:0;
	return rk_poll(pd->pmu,pi->idle_offset,info->idle_mask,wanted);
}

static int rk_reset_memory(rk_pd*pd){
	const rk_pd_info*info=pd->info;
	const rk_pmu_info*pi=pd->pmu->info;
	uint32_t reg=pi->mem_pwr_offset+info->pwr_offset;
	int r;
	if(!info->mem_status_mask)return 0;
	r=rk_poll(
		pd->pmu,pi->chain_status_offset+info->mem_offset,
		info->mem_status_mask,info->mem_status_mask
	);
	if(r)return r;
	for(unsigned i=0;i<2000U;i++)cpu_relax();
	r=rk_write(pd->pmu,reg,info->pwr_mask|info->pwr_w_mask);
	if(r)return r;
	mem_barrier();
	r=rk_poll(
		pd->pmu,pi->mem_status_offset+info->mem_offset,
		info->mem_status_mask,info->mem_status_mask
	);
	if(r)return r;
	r=rk_write(pd->pmu,reg,info->pwr_w_mask);
	if(r)return r;
	mem_barrier();
	return rk_poll(pd->pmu,pi->mem_status_offset+info->mem_offset,info->mem_status_mask,0);
}

static int rk_set_power(rk_pd*pd,bool on){
	const rk_pd_info*info=pd->info;
	const rk_pmu_info*pi=pd->pmu->info;
	bool current,mem_on=false;
	uint32_t value;
	int r;
	if(!info->pwr_mask)return 0;
	r=rk_domain_is_on(pd,&current);
	if(r)return r;
	if(current==on)return 0;
	if(on&&info->mem_status_mask){
		r=rk_domain_mem_is_on(pd,&mem_on);
		if(r)return r;
	}
	if(info->pwr_w_mask){
		value=info->pwr_w_mask;
		if(!on)value|=info->pwr_mask;
		r=rk_write(pd->pmu,pi->pwr_offset+info->pwr_offset,value);
	}else{
		r=regmap_update_bits(
			pd->pmu->map,pi->pwr_offset+info->pwr_offset,
			info->pwr_mask,on?0:info->pwr_mask
		);
	}
	if(r)return r;
	mem_barrier();
	if(mem_on){
		r=rk_reset_memory(pd);
		if(r)return r;
	}
	if(info->repair_mask){
		return rk_poll(
			pd->pmu,pi->repair_status_offset,
			info->repair_mask,on?info->repair_mask:0
		);
	}
	if(info->status_mask)
		return rk_poll(pd->pmu,pi->status_offset,info->status_mask,on?0:info->status_mask);
	return 0;
}

static const uint32_t rk_qos_registers[RK_PD_QOS_REGS]={
	RK_PD_QOS_PRIORITY,RK_PD_QOS_MODE,RK_PD_QOS_BANDWIDTH,
	RK_PD_QOS_SATURATION,RK_PD_QOS_EXTCONTROL,
};

static void rk_qos_save(rk_pd*pd){
	unsigned i,j;
	for(i=0;i<pd->qos_count;i++)for(j=0;j<RK_PD_QOS_REGS;j++)
		(void)regmap_read(
			pd->qos[i],rk_qos_registers[j],
			&pd->qos_save[i*RK_PD_QOS_REGS+j]
		);
}

static void rk_qos_restore(rk_pd*pd){
	unsigned i,j;
	for(i=0;i<pd->qos_count;i++)for(j=0;j<RK_PD_QOS_REGS;j++)
		(void)regmap_write(
			pd->qos[i],rk_qos_registers[j],
			pd->qos_save[i*RK_PD_QOS_REGS+j]
		);
}

static int rk_enable_clocks(rk_pd*pd){
	unsigned i;
	int r;
	for(i=0;i<pd->clock_count;i++)if((r=clk_prepare_enable(pd->clocks[i]))!=0){
		while(i)clk_disable_unprepare(pd->clocks[--i]);
		return r;
	}
	return 0;
}

static void rk_disable_clocks(rk_pd*pd){
	unsigned i=pd->clock_count;
	while(i)clk_disable_unprepare(pd->clocks[--i]);
}

static int rk_enable_supply(rk_pd*pd){
	int r;
	if(!pd->supply||pd->supply_enabled)return 0;
	if((r=regulator_enable(pd->supply))==0)pd->supply_enabled=true;
	return r;
}

static int rk_disable_supply(rk_pd*pd){
	int r;
	if(!pd->supply||!pd->supply_enabled)return 0;
	r=regulator_disable(pd->supply);
	if(!r||r==EALREADY)pd->supply_enabled=false;
	return r==EALREADY||r==EPERM?0:r;
}

static int rk_power_on(power_domain*domain){
	rk_pd*pd=domain?domain->private:NULL;
	bool on,power_touched=false;
	int r,rr,rollback=0;
	if(unlikely(!pd))return EINVAL;
	if(pd->info->need_regulator&&!pd->supply){
		pd->supply=regulator_get_optional(&pd->consumer,"domain");
		if(!pd->supply)return errno?:EPROBE_DEFER;
	}
	if((r=rk_enable_supply(pd))!=0)return r;
	if((r=rk_domain_is_on(pd,&on))!=0)goto fail_supply;
	if(on){
		r=rk_disable_supply(pd);
		return r;
	}
	if((r=rk_enable_clocks(pd))!=0)goto fail_supply;
	if((r=rk_set_clock_ungate(pd,true))!=0)goto disable_clocks;
	power_touched=true;
	if((r=rk_set_power(pd,true))==0&&(r=rk_set_idle(pd,false))==0){
		rk_qos_restore(pd);
	}else{
		rollback=rk_set_idle(pd,true);
		if(!rollback)rollback=rk_set_power(pd,false);
		if(rollback){
			dev_err(
				pd->pmu->dev,
				"failed to roll back power-on of %s after error %d: %d",
				pd->domain.name,r,rollback
			);
		}
	}
	rr=rk_set_clock_ungate(pd,false);
	if(rr)
		dev_warn(pd->pmu->dev,"failed to restore %s clock gating: %d",pd->domain.name,rr);
	disable_clocks:
	rk_disable_clocks(pd);
	if(!r)return 0;
	fail_supply:
	if(!power_touched||(rk_domain_is_on(pd,&on)==0&&!on)){
		rr=rk_disable_supply(pd);
		if(rr)
			dev_warn(pd->pmu->dev,"failed to disable %s supply: %d",pd->domain.name,rr);
	}
	return r;
}

static int rk_power_off(power_domain*domain){
	rk_pd*pd=domain?domain->private:NULL;
	bool on;
	int r,rr,rollback;
	if(unlikely(!pd))return EINVAL;
	if((r=rk_domain_is_on(pd,&on))!=0)return r;
	if(!on){
		return rk_disable_supply(pd);
	}
	if((r=rk_enable_clocks(pd))!=0)return r;
	if((r=rk_set_clock_ungate(pd,true))!=0)goto disable_clocks;
	rk_qos_save(pd);
	if((r=rk_set_idle(pd,true))==0)r=rk_set_power(pd,false);
	if(r){
		rollback=rk_set_power(pd,true);
		if(!rollback)rollback=rk_set_idle(pd,false);
		rk_qos_restore(pd);
		if(rollback){
			dev_err(
				pd->pmu->dev,
				"failed to roll back power-off of %s after error %d: %d",
				pd->domain.name,r,rollback
			);
		}
	}
	rr=rk_set_clock_ungate(pd,false);
	if(rr)
		dev_warn(pd->pmu->dev,"failed to restore %s clock gating: %d",pd->domain.name,rr);
	disable_clocks:
	rk_disable_clocks(pd);
	if(!r){
		rr=rk_disable_supply(pd);
		if(rr)
			dev_warn(pd->pmu->dev,"failed to disable %s supply: %d",pd->domain.name,rr);
	}
	return r;
}

static const power_domain_ops rk_pd_ops={.power_on=rk_power_on,.power_off=rk_power_off};

static int rk_pd_get_resources(rk_pd*pd){
	of_phandle_args args;
	unsigned count=0,i;
	int r;
	if(of_count_u32(&pd->node,"clocks")>=0){
		for(;;count++){
			r=of_parse_phandle_with_args(
				&pd->node,"clocks","#clock-cells",(int)count,&args
			);
			if(r==ENOENT)break;
			if(r)return r;
			if(count>=RK_PD_MAX_CLOCKS)return E2BIG;
		}
		for(i=0;i<count;i++){
			pd->clocks[i]=clk_get_index(&pd->consumer,i);
			if(!pd->clocks[i])return errno?:EPROBE_DEFER;
			pd->clock_count++;
		}
	}
	count=0;
	if(of_count_u32(&pd->node,"pm_qos")>=0){
		for(;;count++){
			r=of_parse_phandle_with_fixed_args(
				&pd->node,"pm_qos",0,(int)count,&args
			);
			if(r==ENOENT)break;
			if(r)return r;
			if(count>=64U)return E2BIG;
		}
		if(count){
			pd->qos=zalloc(sizeof(*pd->qos)*count);
			pd->qos_save=zalloc(sizeof(*pd->qos_save)*count*RK_PD_QOS_REGS);
			if(!pd->qos||!pd->qos_save)return ENOMEM;
		}
		for(i=0;i<count;i++){
			r=of_parse_phandle_with_fixed_args(&pd->node,"pm_qos",0,(int)i,&args);
			if(r)return r;
			pd->qos[i]=syscon_node_to_regmap(&args.node);
			if(!pd->qos[i])return errno?:EPROBE_DEFER;
			pd->qos_count++;
		}
	}
	return 0;
}

void rk_pd_put_resources(rk_pd*pd){
	while(pd->clock_count){
		clk_put(pd->clocks[--pd->clock_count]);
		pd->clocks[pd->clock_count]=NULL;
	}
	if(pd->supply){
		(void)rk_disable_supply(pd);
		regulator_put(pd->supply);
		pd->supply=NULL;
	}
	free(pd->qos_save);
	pd->qos_save=NULL;
	free(pd->qos);
	pd->qos=NULL;
	pd->qos_count=0;
}

static int rk_scan_domains(rk_pmu*pmu,int parent_node,int parent_id){
	fdt tree=of_node_get_fdt(&pmu->dev->of);
	int child,r;
	uint32_t id;
	if((child=fdt_first_subnode(tree,parent_node))<0)return 0;
	do{
		of_node child_of={.fdt=pmu->dev->of.fdt,.node=child};
		int next_parent=parent_id;
		if(!of_is_enabled(&child_of))continue;
		if(
			fdt_getprop_u32(tree,child,"reg",0,&id)>=0&&
			id<pmu->info->domain_count&&pmu->info->domains[id].name
		){
			rk_pd*pd=&pmu->domains[id];
			next_parent=(int)id;
			if(!of_node_get_fdt(&pd->node)){
				pd->node=child_of;
				pd->consumer.of=pd->node;
				r=rk_pd_get_resources(pd);
				if(r)return r;
				pmu->domain_ptrs[id]=&pd->domain;
			}
			if(
				parent_id>=0&&
				(unsigned)parent_id<pmu->info->domain_count&&
				pmu->info->domains[parent_id].name
			){
				r=power_domain_add_parent(&pd->domain,&pmu->domains[parent_id].domain);
				if(r)return r;
			}
		}
		if((r=rk_scan_domains(pmu,child,next_parent))!=0)return r;
	}while((child=fdt_next_subnode(tree,child))>=0);
	return 0;
}

int rk_pmu_probe(device*dev){
	rk_pmu*pmu;
	const rk_pmu_info*info;
	unsigned i,found=0;
	int r;
	if(unlikely(!dev||!(pmu=dev->data)||!dev->of.match||!(info=dev->of.match->data)||info->domain_count>RK_PD_MAX_DOMAINS))return EINVAL;
	memzero(pmu,sizeof(*pmu));
	if(!dev->parent)return EPROBE_DEFER;
	pmu->map=regmap_lookup_by_device(dev->parent);
	if(!pmu->map)return errno?:EPROBE_DEFER;
	pmu->dev=dev;
	pmu->info=info;
	if(info->core_transition_time){
		r=rk_configure_pd_count(pmu,info->core_pwrcnt_offset,info->core_transition_time);
		if(r)goto fail;
	}
	if(info->gpu_pwrcnt_offset){
		r=rk_configure_pd_count(pmu,info->gpu_pwrcnt_offset,info->gpu_transition_time);
		if(r)goto fail;
	}
	for(i=0;i<info->domain_count;i++){
		rk_pd*pd=&pmu->domains[i];
		const rk_pd_info*di=&info->domains[i];
		if(!di->name)continue;
		snprintf(pmu->names[i],sizeof(pmu->names[i]),"%s",di->name);
		pd->pmu=pmu;
		pd->info=di;
		pd->domain=(power_domain){.name=pmu->names[i],.id=i,.ops=&rk_pd_ops,.private=pd};
		snprintf(pd->consumer.id,sizeof(pd->consumer.id),"rk-pd-%u",i);
	}
	if((r=rk_scan_domains(pmu,dev->of.node,-1))!=0)goto fail;
	for(i=0;i<info->domain_count;i++){
		if(pmu->domain_ptrs[i]&&pmu->domains[i].info->need_regulator){
			r=rk_power_off(&pmu->domains[i].domain);
			if(r)goto fail;
		}
	}
	for(i=0;i<info->domain_count;i++)if(pmu->domain_ptrs[i]){
		bool on;
		if((r=rk_domain_is_on(&pmu->domains[i],&on))!=0)goto fail;
		pmu->domains[i].domain.powered=on;
		found++;
	}
	if(!found){
		r=ENODEV;
		goto fail;
	}
	pmu->provider=(power_domain_provider){
		.dev=dev,
		.domains=pmu->domain_ptrs,
		.num_domains=info->domain_count,
		.power_domain_cells=1,
		.xlate=power_domain_simple_xlate,
		.private=pmu,
	};
	if((r=power_domain_provider_register(&pmu->provider))!=0)goto fail;
	dev_info(dev,"Rockchip PMU provider with %u power domains",info->domain_count);
	return 0;
	fail:
	for(i=0;i<info->domain_count;i++)rk_pd_put_resources(&pmu->domains[i]);
	return r;
}

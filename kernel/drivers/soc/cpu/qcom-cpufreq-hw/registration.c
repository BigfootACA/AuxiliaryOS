/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm CPUFREQ HW/EPSS device registration. */

#define TAG "qcom-cpufreq-hw"
#include "qcom-cpufreq-hw.h"

static int qcom_cpufreq_probe(device*dev){
	qcom_cpufreq_hw*owner;
	device_mem*resource;
	uint32_t cells;
	size_t resource_count=0;
	int r;

	if(unlikely(!dev||!dev->data||!dev->of.match||!dev->of.match->data))return EINVAL;
	owner=dev->data;
	memzero(owner,sizeof(*owner));
	owner->dev=dev;
	owner->soc=dev->of.match->data;
	for(resource=dev->res;resource;resource=resource->next){
		qcom_cpufreq_domain*domain;

		if(resource_count>=QCOM_CPUFREQ_MAX_DOMAINS){
			r=E2BIG;
			goto fail;
		}
		domain=&owner->domains[resource_count++];
		domain->owner=owner;
		domain->length=resource->length;
		if(!resource->base||resource->base>(uint64_t)(uintptr_t)-1){
			r=ERANGE;
			goto fail;
		}
		domain->base=(uint8_t*)(uintptr_t)resource->base;
	}
	if(!resource_count){
		r=ENODEV;
		goto fail;
	}
	owner->domain_count=resource_count;
	if(owner->soc->downstream){
		static const char*const names[]={"osm_l3_base","osm_pwrcl_base","osm_perfcl_base"};
		if(resource_count!=ARRAY_SIZE(names)){r=EINVAL;goto fail;}
		for(unsigned i=0;i<ARRAY_SIZE(names);i++){
			int index=fdt_stringlist_search(device_get_fdt(dev),dev->of.node,"reg-names",names[i]);
			if(index<0||(size_t)index>=resource_count){r=EINVAL;goto fail;}
			resource=dev->res;
			while(index--)resource=resource->next;
			owner->domains[i].base=(uint8_t*)(uintptr_t)resource->base;
			owner->domains[i].length=resource->length;
		}
	}
	if(!owner->soc->downstream&&(of_read_u32(&dev->of,"#freq-domain-cells",&cells)!=0||cells!=1U)){
		r=EINVAL;
		goto fail;
	}
	if(of_read_u32(&dev->of,"#clock-cells",&cells)==0&&cells!=1U){
		r=EINVAL;
		goto fail;
	}
	if((r=qcom_cpufreq_collect_cpus(owner))!=0)goto fail;
	if((r=qcom_cpufreq_read_clock(dev,owner->soc->downstream?"xo_ao":"xo",&owner->xo_rate))!=0)goto fail;
	if(owner->soc->downstream)owner->alternate_rate=300000000U;
	else{
		if((r=qcom_cpufreq_read_clock(dev,"alternate",&owner->alternate_rate))!=0)goto fail;
		owner->alternate_rate/=QCOM_CPUFREQ_CLK_HW_DIV;
	}
	if(!owner->alternate_rate){
		r=EINVAL;
		goto fail;
	}
	for(size_t i=0;i<owner->domain_count;i++){
		qcom_cpufreq_domain*domain=&owner->domains[i];

		if(owner->soc->downstream&&!domain->cpu_count)continue;
		if((r=qcom_cpufreq_resource_required(domain))!=0)goto fail;
		domain->enabled=!!(mmio_read32(domain->base+owner->soc->reg_enable)&BIT(0));
		domain->per_core_dcvs=domain->enabled&&!!(mmio_read32(domain->base+owner->soc->reg_dcvs_ctrl)&BIT(0));
		if(domain->enabled&&(r=qcom_cpufreq_read_lut(domain))!=0)goto fail;
		snprintf(domain->clock_name,sizeof(domain->clock_name),"qcom_cpufreq%zu",i);
		if(owner->soc->downstream)continue;
		domain->clock_hw=(clk_hw){
			.name=domain->clock_name,
			.ops=&qcom_cpufreq_clock_ops,
			.private=domain,
		};
		if((r=clk_hw_register(&domain->clock_hw))!=0)goto fail;
		domain->clock_registered=true;
		owner->clock_slots[i]=&domain->clock_hw;
	}
	owner->clock_provider=(clk_provider){
		.dev=dev,
		.of_fdt=of_node_get_fdt(&dev->of),
		.of_node=dev->of.node,
		.clocks=owner->clock_slots,
		.num_clocks=(unsigned)owner->domain_count,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
		.of_node_valid=true,
	};
	if(!owner->soc->downstream){
		if((r=clk_provider_register(&owner->clock_provider))!=0)goto fail;
		owner->provider_registered=true;
	}
	for(size_t i=0;i<owner->domain_count;i++){
		qcom_cpufreq_domain*domain=&owner->domains[i];
		cpufreq_domain_config config;
		cpufreq_opp*opps=NULL;
		size_t opp_count=0;
		size_t icc_count=0;

		if(!domain->enabled){
			if(domain->cpu_count)dev_warn(dev,"frequency domain %zu is not enabled",i);
			continue;
		}
		if(!domain->cpu_count)continue;
		if((r=qcom_cpufreq_validate_shared_opps(domain))!=0)goto fail;
		if((r=qcom_cpufreq_build_opps(domain,&opps,&opp_count,&icc_count))!=0)goto fail;
		config=(cpufreq_domain_config){
			.name=domain->clock_name,
			.dev=dev,
			.cpus=domain->cpus,
			.cpu_count=domain->cpu_count,
			.opps=opps,
			.opp_count=opp_count,
			.icc_count=icc_count,
			.ops=&qcom_cpufreq_domain_ops,
			.driver_data=domain,
			.boost_enabled=false,
		};
		domain->frequency_domain=cpufreq_domain_register(&config);
		r=domain->frequency_domain?0:(errno?:EIO);
		cpufreq_opp_table_free(opps,opp_count);
		if(r)goto fail;
	}
	for(size_t i=0;!owner->soc->downstream&&i<owner->domain_count;i++){
		r=qcom_cpufreq_register_irq(&owner->domains[i],(unsigned)i);
		if(r)goto fail;
	}
	dev_info(
		dev,
		"Qualcomm CPUFreq %s ready: %zu domain%s",
		owner->soc==&qcom_cpufreq_epss?"EPSS":"HW",
		owner->domain_count,
		owner->domain_count==1?"":"s"
	);
	return 0;

fail:
	qcom_cpufreq_cleanup(owner);
	return r;
}

static int qcom_cpufreq_remove(device*dev){
	qcom_cpufreq_hw*owner=dev?dev->data:NULL;
	int r;

	if(unlikely(!owner))return EINVAL;
	if(owner->provider_registered&&(r=clk_provider_unregister(&owner->clock_provider))!=0)return r;
	owner->provider_registered=false;
	qcom_cpufreq_cleanup(owner);
	return 0;
}

static const of_match qcom_cpufreq_matches[]={
	{.compatible="qcom,clk-cpu-osm-v2",.data=&qcom_cpufreq_osm_v2},
	{.compatible="qcom,qcm2290-cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,qcs615-cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,sc7180-cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,sc8180x-cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,sdm670-cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,sdm845-cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,sm6115-cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,sm6350-cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,sm8150-cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,eliza-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,milos-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,qcs8300-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,qdu1000-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sa8255p-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sa8775p-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sar2130p-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sc7280-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sc8280xp-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sdx75-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sm4450-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sm6375-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sm8250-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sm8350-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sm8450-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sm8550-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,sm8650-cpufreq-epss",.data=&qcom_cpufreq_epss},
	{.compatible="qcom,cpufreq-hw",.data=&qcom_cpufreq_v1},
	{.compatible="qcom,cpufreq-epss",.data=&qcom_cpufreq_epss},
	{},
};

static driver qcom_cpufreq_driver={
	.id="qcom-cpufreq-hw",
	.name="Qualcomm CPUFreq HW/EPSS",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(qcom_cpufreq_hw),
	.of=(of_match*)qcom_cpufreq_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
	.probe=qcom_cpufreq_probe,
	.remove=qcom_cpufreq_remove,
};

REGISTER_DRIVER(qcom_cpufreq_driver);

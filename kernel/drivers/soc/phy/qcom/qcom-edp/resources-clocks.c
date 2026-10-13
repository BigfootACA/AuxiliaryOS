// SPDX-License-Identifier: GPL-2.0
#define TAG "qcom-edp-phy"
#include"qcom-edp.h"

static uint64_t edp_link_recalc(clk_hw*hw,uint64_t parent_rate){
	qcom_edp*edp=hw?hw->private:NULL;
	(void)parent_rate;
	return edp?(uint64_t)edp->opts.link_rate*100000U:0;
}

static uint64_t edp_pixel_recalc(clk_hw*hw,uint64_t parent_rate){
	qcom_edp*edp=hw?hw->private:NULL;
	(void)parent_rate;
	if(!edp)return 0;
	switch(edp->opts.link_rate){
		case 1620:return 1620000000ULL/2U;
		case 2700:return 2700000000ULL/2U;
		case 5400:return 5400000000ULL/4U;
		case 8100:return 8100000000ULL/6U;
		default:return 0;
	}
}

static const clk_ops edp_link_clk_ops={.recalc_rate=edp_link_recalc};
static const clk_ops edp_pixel_clk_ops={.recalc_rate=edp_pixel_recalc};

static device_mem*edp_resource(device*dev,unsigned index){
	device_mem*mem=dev?dev->res:NULL;
	while(mem&&index--)mem=mem->next;
	return mem;
}

int edp_map_resources(qcom_edp*edp){
	edp_region*regions[4]={&edp->edp,&edp->tx0,&edp->tx1,&edp->pll};
	for(unsigned i=0;i<4U;i++){
		device_mem*mem=edp_resource(edp->dev,i);
		if(!mem||!mem->length||mem->length>SIZE_MAX)return EINVAL;
		regions[i]->base=(uint8_t*)(uintptr_t)mem->base;
		regions[i]->length=(size_t)mem->length;
	}
	if(
		!edp_region_valid(&edp->edp,DP_PHY_STATUS)||
		!edp_region_valid(&edp->tx0,TXN_LDO_CONFIG)||
		!edp_region_valid(&edp->tx1,TXN_LDO_CONFIG)||
		!edp_region_valid(&edp->pll,edp->cfg->regs->cmn_status)||
		!edp_region_valid(&edp->pll,edp->cfg->regs->ready_status)
	)return ERANGE;
	return 0;
}

void edp_put_resources(qcom_edp*edp){
	for(unsigned i=0;i<EDP_SUPPLY_COUNT;i++)if(edp->supplies[i]){
		(void)regulator_set_load(edp->supplies[i],0);
		regulator_put(edp->supplies[i]);
		edp->supplies[i]=NULL;
	}
	for(unsigned i=0;i<edp->clock_count;i++)if(edp->clocks[i]){
		clk_put(edp->clocks[i]);
		edp->clocks[i]=NULL;
	}
	edp->clock_count=0;
}

int edp_get_resources(qcom_edp*edp){
	static const char*const supplies[EDP_SUPPLY_COUNT]={"vdda-phy","vdda-pll"};
	static const int loads[EDP_SUPPLY_COUNT]={21800,36000};
	int count=of_count_string(&edp->dev->of,"clock-names"),r;
	if(count<2||count>(int)EDP_MAX_CLOCKS)return EINVAL;
	for(int i=0;i<count;i++){
		edp->clocks[i]=clk_get_index(edp->dev,(unsigned)i);
		if(!edp->clocks[i])return errno?:EPROBE_DEFER;
		edp->clock_count++;
	}
	for(unsigned i=0;i<EDP_SUPPLY_COUNT;i++){
		edp->supplies[i]=regulator_get(edp->dev,supplies[i]);
		if(!edp->supplies[i])return errno?:EPROBE_DEFER;
		if((r=regulator_set_load(edp->supplies[i],loads[i]))!=0)return r;
	}
	return 0;
}

int edp_unregister_clocks(qcom_edp*edp){
	int r;
	if(edp->clock_provider_registered){
		if((r=clk_provider_unregister(&edp->clock_provider))!=0)return r;
		edp->clock_provider_registered=false;
	}
	while(edp->clock_hw_registered){
		unsigned index=edp->clock_hw_registered-1U;
		if((r=clk_hw_unregister(edp->clock_hws[index]))!=0)return r;
		edp->clock_hw_registered=index;
	}
	return 0;
}

int edp_register_clocks(qcom_edp*edp){
	uint32_t cells;
	int cleanup,r;
	if(of_read_u32(&edp->dev->of,"#clock-cells",&cells)<0||cells!=1)return EINVAL;
	snprintf(edp->clock_names[0],sizeof(edp->clock_names[0]),"%s::link_clk",edp->dev->id);
	snprintf(edp->clock_names[1],sizeof(edp->clock_names[1]),"%s::vco_div_clk",edp->dev->id);
	edp->link_hw=(clk_hw){
		.name=edp->clock_names[0],
		.ops=&edp_link_clk_ops,
		.private=edp,
	};
	edp->pixel_hw=(clk_hw){
		.name=edp->clock_names[1],
		.ops=&edp_pixel_clk_ops,
		.private=edp,
	};
	edp->clock_hws[0]=&edp->link_hw;
	edp->clock_hws[1]=&edp->pixel_hw;
	for(;edp->clock_hw_registered<2U;edp->clock_hw_registered++)
		if((r=clk_hw_register(edp->clock_hws[edp->clock_hw_registered]))!=0)goto fail;
	edp->clock_provider=(clk_provider){
		.dev=edp->dev,
		.of_fdt=of_node_get_fdt(&edp->dev->of),
		.of_node=edp->dev->of.node,
		.clocks=edp->clock_hws,
		.num_clocks=2,
		.clock_cells=1,
		.of_node_valid=true,
	};
	if((r=clk_provider_register(&edp->clock_provider))!=0)goto fail;
	edp->clock_provider_registered=true;
	return 0;
fail:
	cleanup=edp_unregister_clocks(edp);
	if(cleanup)return cleanup;
	return r;
}

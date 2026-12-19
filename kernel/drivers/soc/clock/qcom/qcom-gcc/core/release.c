#define TAG "qcom-gcc-release"
#include"qcom-gcc-private.h"

static void qcom_gcc_republish(qcom_gcc_data*data,bool clocks,bool resets,bool domains){
	if(clocks)(void)clk_provider_register(&data->clock_provider);
	if(resets)(void)reset_controller_register(&data->reset);
	if(domains)(void)power_domain_provider_register(&data->domain_provider);
}

static void qcom_gcc_drop_park_votes(qcom_gcc_data*data){
	for(unsigned id=0;data->clocks&&data->profile&&id<data->profile->num_clocks;id++){
		qcom_gcc_clock*clock=&data->clocks[id];
		if(!clock->park_vote.hw)
			continue;
		clk_disable_unprepare(&clock->park_vote);
		clock->park_vote.hw=NULL;
	}
}

static int qcom_gcc_unpublish(qcom_gcc_data*data,bool clocks,bool resets,bool domains){
	bool clocks_removed=false,resets_removed=false,domains_removed=false;
	int r;
	if(domains){
		if((r=power_domain_provider_unregister(&data->domain_provider)))return r;
		domains_removed=true;
	}
	if(resets){
		if((r=reset_controller_unregister(&data->reset)))goto rollback;
		resets_removed=true;
	}
	if(clocks){
		if((r=clk_provider_unregister(&data->clock_provider)))goto rollback;
		clocks_removed=true;
	}
	qcom_gcc_drop_park_votes(data);
	if (data->registered_count) {
		r = clk_hw_bulk_unregister(data->registered_hws, data->registered_count);
		if (r)
			goto rollback;
	}
	clk_provider_boot_handoff_abort(&data->clock_provider);
	data->registered_count=0;
	return 0;
rollback:
	qcom_gcc_republish(data,clocks_removed,resets_removed,domains_removed);
	return r;
}

static int qcom_gcc_disable_owned_supplies(qcom_gcc_data*data,uint64_t*disabled){
	unsigned id;
	int r;
	if(unlikely(!disabled))return EINVAL;
	*disabled=0;
	if(!data->domains||!data->profile)return 0;
	for(id=0;id<data->profile->num_gdscs;id++){
		qcom_gcc_domain*gdsc=&data->domains[id];
		if(!gdsc->supply_enabled)continue;
		if((r=qcom_gdsc_supply_disable(gdsc)))goto restore;
		*disabled|=UINT64_C(1)<<id;
	}
	return 0;
restore:
	while(id--)if(*disabled&(UINT64_C(1)<<id))
		(void)qcom_gdsc_supply_enable(&data->domains[id]);
	return r;
}

static void qcom_gcc_restore_owned_supplies(qcom_gcc_data*data,uint64_t disabled){
	if(!data->domains||!data->profile)return;
	for(unsigned id=0;id<data->profile->num_gdscs;id++)
		if(disabled&(UINT64_C(1)<<id))
			(void)qcom_gdsc_supply_enable(&data->domains[id]);
}

int qcom_gcc_release(qcom_gcc_data*data,bool provider_registered,bool reset_registered,bool domains_registered){
	uint64_t disabled;
	int r;
	if((r=qcom_gcc_disable_owned_supplies(data,&disabled)))return r;
	if((r=qcom_gcc_unpublish(data,provider_registered,reset_registered,domains_registered))){
		qcom_gcc_restore_owned_supplies(data,disabled);
		return r;
	}
	while(data->num_supplies){
		qcom_gcc_regulator*supply=&data->supplies[data->num_supplies-1U];
		if(supply->enabled){
			if((r=regulator_disable(supply->reg)))return r;
			supply->enabled=false;
		}
		if((r=regulator_put_checked(supply->reg)))return r;
		data->num_supplies--;
	}
	if(data->domains&&data->profile)
		for(unsigned id=0;id<data->profile->num_gdscs;id++)
			if(data->domains[id].supply)regulator_put(data->domains[id].supply);
	if(data->parent_domain)power_domain_put(data->parent_domain);
	if(data->clocks&&data->profile)for(unsigned id=0;id<data->profile->num_clocks;id++){
		qcom_gcc_clock*clock=&data->clocks[id];
		if(clock->parent_handles)for(unsigned index=0;index<clock->desc->parent_count;index++)
			if(clock->parent_handles[index])clk_put(clock->parent_handles[index]);
		free(clock->parent_handles);
		free(clock->parent_hws);
	}
	free(data->binding_domain_slots);
	free(data->domain_slots);
	free(data->domains);
	free(data->registered_hws);
	free(data->hws);
	free(data->clocks);
	free(data->banks);
	free(data->supplies);
	data->binding_domain_slots=NULL;
	data->domain_slots=NULL;
	data->domains=NULL;
	data->registered_hws=NULL;
	data->hws=NULL;
	data->clocks=NULL;
	data->banks=NULL;
	data->parent_domain=NULL;
	data->supplies=NULL;
	data->num_banks=0;
	return 0;
}

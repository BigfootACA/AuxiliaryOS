#define TAG "qcom-gcc"
#include"qcom-gcc-private.h"
#include<kernel/core/cmdline.h>

static uint32_t trace_probe;
REGISTER_CMDLINE(qcom_gcc_trace_probe){
	.key="qcom_gcc.trace_probe=",.type=cmd_cb_unsigned,
	.target.uint32=&trace_probe,.val_len=sizeof(trace_probe),
	.min.uint32=0,.max.uint32=1,
};

static void qcom_gcc_probe_trace(qcom_gcc_data*data,const char*stage,const char*name){
	if(trace_probe)dev_dbg(data->dev,"probe %s: %s",stage,name?:data->profile->compatible);
}

/* An RPMh rail nothing has voted yet has no voltage to read; any other failed read stops the vote. */
static int qcom_gcc_supply_on(regulator*supply,const qcom_gcc_supply*desc){
	int voltage=regulator_get_voltage(supply);
	int r;
	if(voltage==-ENOTSUP)
		voltage=(int)desc->min_uV;
	else if(voltage<0)
		return -voltage;
	r=regulator_set_voltage(supply,MAX(voltage,(int)desc->min_uV),INT_MAX);
	return r?r:regulator_enable(supply);
}

/* The group's registration supplies stay on until every root of the controller is parked. */
static int qcom_gcc_registration_vote(qcom_gcc_data*data,const qcom_gcc_profile_group*group){
	if(!group->num_registration_supplies)
		return 0;
	data->registration_supplies=zalloc(sizeof(*data->registration_supplies)*group->num_registration_supplies);
	if(!data->registration_supplies)
		return ENOMEM;
	for(unsigned i=0;i<group->num_registration_supplies;i++){
		const qcom_gcc_supply*desc=&group->registration_supplies[i];
		regulator*supply=regulator_get_optional(data->dev,desc->name);
		qcom_gcc_regulator*handle;
		int r;
		if(!supply){
			r=errno;
			errno=0;
			if(!r||r==ENODEV||r==ENOENT)
				continue;
			return r;
		}
		handle=&data->registration_supplies[data->num_registration_supplies++];
		handle->reg=supply;
		r=qcom_gcc_supply_on(supply,desc);
		if(r)
			return r;
		handle->enabled=true;
	}
	return 0;
}

/* A handle leaves only once both its disable and its put succeeded, so a failed cleanup can be retried. */
int qcom_gcc_registration_unvote(qcom_gcc_data*data){
	int r;
	while(data->num_registration_supplies){
		qcom_gcc_regulator*supply=&data->registration_supplies[data->num_registration_supplies-1U];
		if(supply->enabled){
			r=regulator_disable(supply->reg);
			if(r)
				return r;
			supply->enabled=false;
		}
		r=regulator_put_checked(supply->reg);
		if(r)
			return r;
		data->num_registration_supplies--;
	}
	free(data->registration_supplies);
	data->registration_supplies=NULL;
	return 0;
}

static int qcom_gcc_probe(device*dev){
	qcom_gcc_data*data;
	const qcom_gcc_profile_group*group;
	const qcom_gcc_profile*profile;
	device_mem*resource;
	bool provider_registered=false,reset_registered=false;
	int r;
	if(unlikely(!dev||(data=dev->data)==NULL||!dev->of.match||(group=dev->of.match->data)==NULL||!dev->res))RET(EINVAL);
	memset(data,0,sizeof(*data));
	for(unsigned i=0;i<group->num_bindings;i++)
		if(strcmp(group->bindings[i].compatible,dev->of.match->compatible)==0)data->binding=&group->bindings[i];
	if(group->dtb_begin){
		if((uintptr_t)group->dtb_end<=(uintptr_t)group->dtb_begin)return EINVAL;
		r=qcom_gcc_profile_load(group->dtb_begin,(uintptr_t)group->dtb_end-(uintptr_t)group->dtb_begin,
			dev->of.match->compatible,&data->owned_profile);
		if(r)return r;
		profile=&data->owned_profile->profile;
	}else profile=data->binding?data->binding->profile:qcom_gcc_find_compatible_profile(group,dev->of.match->compatible);
	if(unlikely(!profile))RET(ENODEV);
	data->dev=dev;
	data->profile=profile;
	data->match_data = group;
	qcom_gcc_probe_trace(data,"begin",NULL);
	spinlock_init(&data->lock);
	if(!profile->num_banks){
		r=EINVAL;
		goto fail;
	}
	if(!(data->banks=zalloc(sizeof(*data->banks)*profile->num_banks)))
		goto no_memory;
	data->num_banks=profile->num_banks;
	resource=dev->res;
	for(unsigned bank=0;bank<profile->num_banks;bank++){
		if(!resource){
			r=ENODEV;
			goto fail;
		}
		if(resource->length>SIZE_MAX||resource->base>(uint64_t)(uintptr_t)-1){
			r=EOVERFLOW;
			goto fail;
		}
		if(resource->length<sizeof(uint32_t)){
			r=ERANGE;
			goto fail;
		}
		data->banks[bank]=(qcom_gcc_bank){
			.base=(uint8_t*)(uintptr_t)resource->base,
			.size=(size_t)resource->length,
		};
		resource=resource->next;
	}
	if((r=qcom_gcc_validate(data))!=0)goto fail;
	unsigned num_supplies=data->owned_profile?data->owned_profile->num_supplies:group->num_supplies;
	const qcom_gcc_supply*supplies=data->owned_profile?data->owned_profile->supplies:group->supplies;
	if(num_supplies){
		data->supplies=zalloc(sizeof(*data->supplies)*num_supplies);
		if(!data->supplies)goto no_memory;
		for(unsigned i=0;i<num_supplies;i++){
			const qcom_gcc_supply*desc=&supplies[i];
			regulator*supply=regulator_get_optional(dev,desc->name);
			if(!supply){
				r=errno;
				if(!r||r==ENODEV||r==ENOENT)continue;
				goto fail;
			}
			qcom_gcc_regulator*handle=&data->supplies[data->num_supplies++];
			handle->reg=supply;
			if((r=qcom_gcc_supply_on(supply,desc))!=0)goto fail;
			handle->enabled=true;
		}
	}
	if(profile->num_clocks){
		data->clocks=zalloc(sizeof(*data->clocks)*profile->num_clocks);
		data->hws=zalloc(sizeof(*data->hws)*profile->num_clocks);
		data->registered_hws=zalloc(sizeof(*data->registered_hws)*profile->num_clocks);
		if(!data->clocks||!data->hws||!data->registered_hws)goto no_memory;
	}
	for(unsigned id=0;id<profile->num_clocks;id++){
		const qcom_gcc_clock_desc*desc=&profile->clocks[id];
		qcom_gcc_clock*clock=&data->clocks[id];
		if(!desc->name)continue;
		clock->owner=data;
		clock->desc=desc;
		clock->hw=(clk_hw){.name=desc->name,.ops=qcom_clock_ops(desc->type),.private=clock};
		data->hws[id]=&clock->hw;
	}
	for(unsigned id=0;id<profile->num_clocks;id++)if(data->hws[id]){
		const qcom_gcc_clock_desc*desc=&profile->clocks[id];
		qcom_gcc_clock*clock=&data->clocks[id];
		clk_hw*hw=data->hws[id];
		if(desc->parent_count){
			clock->parent_handles=zalloc(sizeof(*clock->parent_handles)*desc->parent_count);
			clock->parent_hws=zalloc(sizeof(*clock->parent_hws)*desc->parent_count);
			if(!clock->parent_handles||!clock->parent_hws)goto no_memory_fail;
			hw->parents=clock->parent_hws;
			hw->num_parents=desc->parent_count;
			for(unsigned index=0;index<desc->parent_count;index++)
				(void)qcom_parent_resolve(clock,index);
		}
	}
	if (profile->num_clocks) {
		data->clock_provider = (clk_provider) {
			.dev = dev,
			.clocks = data->hws,
			.num_clocks = profile->num_clocks,
			.clock_cells = 1,
			.xlate = qcom_gcc_xlate,
		};
		r = clk_provider_boot_handoff(&data->clock_provider);
		if (r)
			goto fail;
		/* Only profiles that opt in snapshot and retain the firmware state. */
		if (profile->hold_boot_handoff &&
		    (r = qcom_gcc_handoff_hold(data)) != 0)
			goto fail;
	}
	r = qcom_gcc_registration_vote(data, group);
	if (r)
		goto fail;
	qcom_gcc_probe_trace(data,"keepalive",NULL);
	r = qcom_gcc_initialize(data);
	if (r)
		goto fail;
	for (unsigned int id = 0; id < profile->num_clocks; id++) {
		const qcom_gcc_clock_desc *desc = &profile->clocks[id];
		qcom_gcc_clock *clock = &data->clocks[id];
		clk_hw *hw = data->hws[id];

		if (!hw)
			continue;
		if(qcom_is_rcg(desc->type)){
			qcom_gcc_probe_trace(data,"root",desc->name);
			if((r=qcom_rcg_initialize(clock))!=0){
				if(r==EPROBE_DEFER)
					dev_dbg(dev,"%s registration deferred",desc->name);
				else
					dev_err(dev,"%s failed registration initialization: %s",desc->name,strerror(r));
				goto fail;
			}
		}
		if((desc->flags&QCOM_CLK_RATE_PARENT)&&desc->type!=QCOM_CLK_RCG2)
			hw->flags|=CLK_SET_RATE_PARENT;
		if((r=clk_hw_register(hw))!=0)goto fail;
		data->registered_hws[data->registered_count++]=hw;
	}
	/* Every root is parked: drop the registration votes together. */
	r = qcom_gcc_registration_unvote(data);
	if (r)
		goto fail;
	if(profile->num_clocks){
		qcom_gcc_probe_trace(data,"clock provider",NULL);
		if((r=clk_provider_register(&data->clock_provider))!=0)goto fail;
		provider_registered=true;
	}
	if(profile->num_resets){
		data->reset=(reset_controller){
			.dev=dev,.ops=&qcom_reset_ops,.private=data,
			.count=data->binding&&data->binding->reset_ids?data->binding->num_reset_ids:profile->num_resets,
		};
		if((r=reset_controller_register(&data->reset))!=0)goto fail;
		reset_registered=true;
	}
	if(profile->num_gdscs){
		data->parent_domain=power_domain_get_index(dev,0);
		if(!data->parent_domain&&errno&&errno!=ENOENT&&errno!=ENODEV){
			r=errno;
			goto fail;
		}
		errno=0;
		data->domains=zalloc(sizeof(*data->domains)*profile->num_gdscs);
		data->domain_slots=zalloc(sizeof(*data->domain_slots)*profile->num_gdscs);
		if(!data->domains||!data->domain_slots)goto no_memory_fail;
		for(unsigned id=0;id<profile->num_gdscs;id++){
			const qcom_gcc_gdsc_desc*desc=&profile->gdscs[id];
			qcom_gcc_domain*gdsc=&data->domains[id];
			if(!desc->name)continue;
			gdsc->owner=data;
			gdsc->desc=desc;
			if(desc->supply){
				gdsc->supply=regulator_get_optional(dev,desc->supply);
				if(!gdsc->supply){
					r=errno;
					if(r&&r!=ENODEV&&r!=ENOENT)goto fail;
					errno=0;
				}
			}
			gdsc->domain=(power_domain){.name=desc->name,.id=id,.ops=&qcom_gdsc_ops,.private=gdsc,
				.flags=desc->flags&QCOM_GDSC_CLEAR_BOOT_RETENTION?POWER_DOMAIN_CYCLE_DISCARDS_STATE:0};
			data->domain_slots[id]=&gdsc->domain;
		}
		for(unsigned id=0;id<profile->num_gdscs;id++){
			const qcom_gcc_gdsc_desc*desc=&profile->gdscs[id];
			qcom_gcc_domain*gdsc=&data->domains[id];
			power_domain*parent=NULL;
			if(!desc->name)continue;
			if(desc->parent>=0)parent=data->domain_slots[desc->parent];
			else if(data->parent_domain)parent=data->parent_domain->domain;
			if(parent&&(r=power_domain_add_parent(&gdsc->domain,parent))!=0)
				goto fail;
			qcom_gcc_probe_trace(data,"domain",desc->name);
			if((r=qcom_gdsc_initialize(gdsc))!=0)goto fail;
		}
		unsigned num_slots=0;
		power_domain**slots=qcom_gcc_domain_slots(data,&num_slots);
		if(!slots)goto no_memory_fail;
		data->domain_provider=(power_domain_provider){
			.dev=dev,
			.domains=slots,
			.num_domains=num_slots,
			.power_domain_cells=1,
			.xlate=power_domain_simple_xlate,
		};
		if((r=power_domain_provider_register(&data->domain_provider))!=0)goto fail;
	}
	/* Roots need the check too, with or without domains. */
	r=qcom_gcc_handoff_register(data);
	if(r)
		goto fail;
	dev_info(
		dev,"%s: %u clocks, %u resets, %u power domains",
		profile->compatible,profile->num_clocks,profile->num_resets,
		profile->num_gdscs
	);
	return 0;
no_memory_fail:
	r=ENOMEM;
	goto fail;
no_memory:
	r=ENOMEM;
	fail:
	{
		int unvoted=qcom_gcc_registration_unvote(data);
		int cleanup=qcom_gcc_release(data,provider_registered,reset_registered,data->domain_provider.registered);
		if(!cleanup)
			cleanup=unvoted;
		if(cleanup){
			data->probe_cleanup_pending=true;
			dev->remove_pending=true;
			r=cleanup;
		}
	}
	return r;
}

static int qcom_gcc_remove(device*dev){
	qcom_gcc_data*data=dev?dev->data:NULL;
	int r;
	if(unlikely(!data||!data->profile))return EINVAL;
	if(!data->probe_cleanup_pending)
		for(unsigned id=0;data->domains&&id<data->profile->num_gdscs;id++)
			if(data->domains[id].supply_enabled)return EBUSY;
	if((r=qcom_gcc_registration_unvote(data))!=0)
		return r;
	r=qcom_gcc_release(data,data->clock_provider.registered,data->reset.registered,data->domain_provider.registered);
	if(!r)data->probe_cleanup_pending=false;
	return r;
}

static const of_match qcom_gcc_of_match[]={
	{"qcom,gcc-sdm660",&qcom_gcc_sdm660_profiles},
	{"qcom,gcc-sdm630",&qcom_gcc_sdm660_profiles},
	{"qcom,gcc-sdm670",&qcom_gcc_sdm670_profiles},
	{"qcom,gcc-msm8916",&qcom_gcc_msm8916_profiles},
	{"qcom,gcc-sdm845",&qcom_gcc_sdm845_profiles},
	{"qcom,gcc-sdm845-v2",&qcom_gcc_sdm845_profiles},
	{"qcom,gcc-sdm845-v2.1",&qcom_gcc_sdm845_profiles},
	{"qcom,gcc-sc7280",&qcom_gcc_sc7280_profiles},
	{"qcom,gcc-sc8280xp",&qcom_gcc_sc8280xp_profiles},
	{"qcom,gcc-sm8250",&qcom_gcc_sm8250_profiles},
	{"qcom,sm8550-gcc",&qcom_gcc_sm8550_profiles},
	{"qcom,kalama-gcc",&qcom_gcc_sm8550_profiles},
	{"qcom,kalama-gcc-v2",&qcom_gcc_sm8550_profiles},
	{"qcom,sm8550-camcc",&qcom_gcc_sm8550_camera_profiles},
	{"qcom,kalama-camcc",&qcom_gcc_sm8550_camera_profiles},
	{"qcom,kalama-camcc-v2",&qcom_gcc_sm8550_camera_profiles},
	{"qcom,sm8650-gcc",&qcom_gcc_sm8650_profiles},
	{"qcom,sm8750-gcc",&qcom_gcc_sm8750_profiles},
	{"qcom,sun-gcc",&qcom_gcc_sm8750_profiles},
	{"qcom,kaanapali-gcc",&qcom_gcc_kaanapali_profiles},
	{"qcom,canoe-gcc",&qcom_gcc_kaanapali_profiles},
	{"qcom,eliza-gcc",&qcom_gcc_eliza_profiles},
	{"qcom,kera-gcc",&qcom_gcc_eliza_profiles},
	{"qcom,sc8180x-dispcc",&qcom_gcc_display_profiles},
	{"qcom,sm8150-dispcc",&qcom_gcc_display_profiles},
	{"qcom,sm8250-dispcc",&qcom_gcc_display_profiles},
	{"qcom,sm8350-dispcc",&qcom_gcc_display_profiles},
	{"qcom,sm8550-dispcc",&qcom_gcc_display_sm8550_profiles},
	{"qcom,sm8750-dispcc",&qcom_gcc_display_profiles},
	{"qcom,kalama-dispcc",&qcom_gcc_display_sm8550_profiles},
	{"qcom,sun-dispcc",&qcom_gcc_display_profiles},
	{"qcom,eliza-dispcc",&qcom_gcc_display_eliza_profiles},
	{"qcom,kera-dispcc",&qcom_gcc_display_eliza_profiles},
	{"qcom,sdm845-gpucc",&qcom_gcc_sdm845_profiles},
	{"qcom,gpucc-sdm845-v2",&qcom_gcc_sdm845_gpu_legacy_profiles},
	{"qcom,sdm845-videocc",&qcom_gcc_sdm845_profiles},
	{"qcom,video_cc-sdm845-v2",&qcom_gcc_sdm845_profiles},
	{"qcom,sdm845-camcc",&qcom_gcc_sdm845_profiles},
	{"qcom,sm8250-camcc",&qcom_gcc_sdm845_profiles},
	{"qcom,sm8750-camcc",&qcom_gcc_sdm845_profiles},
	{"qcom,sun-camcc",&qcom_gcc_sdm845_profiles},
	{"qcom,sun-gpucc",&qcom_gcc_sm8750_gpu_profiles},
	{"qcom,sm8750-gpucc",&qcom_gcc_sm8750_gpu_profiles},
	{"qcom,canoe-gpucc",&qcom_gcc_kaanapali_gpu_profiles},
	{"qcom,canoe-gx_clkctl",&qcom_gcc_kaanapali_gpu_profiles},
	{"qcom,sm8550-gpucc",&qcom_gcc_sm8550_gpu_profiles},
	{"qcom,kalama-gpucc",&qcom_gcc_sm8550_gpu_profiles},
	{"qcom,sm8750-videocc",&qcom_gcc_sm8750_video_profiles},
	{"qcom,sun-videocc-v2",&qcom_gcc_sm8750_video_profiles},
	{"qcom,sm8750-cambistmclkcc",&qcom_gcc_sdm845_profiles},
	{"qcom,sdm845-dispcc",&qcom_gcc_sdm845_profiles},
	{"qcom,dispcc-sdm845",&qcom_gcc_sdm845_profiles},
	{"qcom,dispcc-sdm845-v2",&qcom_gcc_sdm845_profiles},
	{"qcom,sdm845-lpasscc",&qcom_gcc_sdm845_profiles},
	{"qcom,sc7280-gpucc",&qcom_gcc_sc7280_profiles},
	{"qcom,sc7280-videocc",&qcom_gcc_sc7280_profiles},
	{"qcom,sc7280-camcc",&qcom_gcc_sc7280_profiles},
	{"qcom,sc7280-dispcc",&qcom_gcc_sc7280_profiles},
	{"qcom,sc7280-lpasscc",&qcom_gcc_sc7280_profiles},
	{"qcom,sc7280-lpassaudiocc",&qcom_gcc_sc7280_profiles},
	{"qcom,qcm6490-lpassaudiocc",&qcom_gcc_sc7280_profiles},
	{"qcom,sc7280-lpassaoncc",&qcom_gcc_sc7280_profiles},
	{"qcom,sc7280-lpasscorecc",&qcom_gcc_sc7280_profiles},
	{"qcom,sc7280-lpasshm",&qcom_gcc_sc7280_profiles},
	{"qcom,sc8280xp-gpucc",&qcom_gcc_sc8280xp_profiles},
	{"qcom,sc8280xp-videocc",&qcom_gcc_sc8280xp_profiles},
	{"qcom,sm8350-videocc",&qcom_gcc_sc8280xp_profiles},
	{"qcom,sc8280xp-camcc",&qcom_gcc_sc8280xp_profiles},
	{"qcom,sc8280xp-dispcc0",&qcom_gcc_sc8280xp_profiles},
	{"qcom,sc8280xp-dispcc1",&qcom_gcc_sc8280xp_profiles},
	{"qcom,sc8280xp-lpassaudiocc",&qcom_gcc_sc8280xp_profiles},
	{"qcom,sc8280xp-lpasscc",&qcom_gcc_sc8280xp_profiles},
	{NULL,NULL},
};

extern const struct driver_acpi_ops qcom_gcc_acpi;

static driver qcom_gcc_driver={
	.acpi=&qcom_gcc_acpi,
	.id="qcom-gcc",
	.name="Qualcomm Global Clock Controller",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(qcom_gcc_data),
	.probe=qcom_gcc_probe,
	.remove=qcom_gcc_remove,
	.of=(of_match*)qcom_gcc_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_gcc_driver);

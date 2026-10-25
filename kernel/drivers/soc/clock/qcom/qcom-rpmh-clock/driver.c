#include "rpmh-clock.h"

#define RPMH_DOWNSTREAM_XO_RATE 38400000ULL

static uint32_t rpmh_aux_le32(const uint8_t*value){
	return (uint32_t)value[0]|((uint32_t)value[1]<<8)|
		((uint32_t)value[2]<<16)|((uint32_t)value[3]<<24);
}

static clk_hw*rpmh_clock_binding_xlate(clk_provider*provider,const uint32_t*args,unsigned count){
	rpmh_clock_data*data=provider?provider->dev->data:NULL;
	uint32_t id;
	if(!data||!data->binding||count!=1||args[0]>=data->binding->count)return NULL;
	id=data->binding->ids[args[0]];
	return clk_provider_simple_xlate(provider,&id,1);
}

int rpmh_clock_register(rpmh_clock_data*data){
	int cleanup,r;
	if(unlikely(!data||!data->dev))return EINVAL;
	if(data->registered)RET(EBUSY);
	for(unsigned id=0;id<RPMH_CLOCK_COUNT;id++)if(data->hws[id]){
		if((r=clk_hw_register(data->hws[id]))!=0)goto fail;
		data->registered=id+1;
	}
	data->provider=(clk_provider){
		.dev=data->dev,
		.clocks=data->hws,
		.num_clocks=RPMH_CLOCK_COUNT,
		.clock_cells=1,
		.xlate=data->binding?rpmh_clock_binding_xlate:clk_provider_simple_xlate,
	};
	if((r=clk_provider_register(&data->provider))!=0)goto fail;
	return 0;
fail:
	if(!data->registered)return r;
	cleanup=clk_hw_bulk_unregister(data->hws,data->registered);
	if(cleanup){
		data->dev->remove_pending=true;
		return cleanup;
	}
	data->registered=0;
	return r;
}

static int rpmh_clock_probe(device*dev){
	rpmh_clock_data*data;
	const rpmh_clock_profile*profile;
	int r;
	if(unlikely(!dev||!dev->data||!dev->of.match))RET(EINVAL);
	data=dev->data;
	profile=dev->of.match->data;
	if(unlikely(!profile))RET(EINVAL);
	memset(data,0,sizeof(*data));
	data->dev=dev;
	for(unsigned i=0;i<rpmh_clock_binding_count;i++)
		if(strcmp(rpmh_clock_bindings[i].compatible,dev->of.match->compatible)==0)data->binding=&rpmh_clock_bindings[i];
	spinlock_init(&data->lock);
	errno=0;
	data->parent=clk_get_optional(dev,"xo");
	if(!data->parent&&errno)return errno;
	if(!data->parent&&profile->cxo_from_pad){
		data->parent=clk_get_by_name(dev,"xo_board");
		if(!data->parent)return EPROBE_DEFER;
	}
	if(data->parent)data->parent_hw=data->parent->hw;
	else data->parent_hw=clk_fixed_rate_init(
		&data->fixed_parent,"xo_board",RPMH_DOWNSTREAM_XO_RATE
	);
	if(!data->parent_hw)return errno?:EINVAL;
	for(unsigned id=0;id<RPMH_CLOCK_COUNT;id++){
		const rpmh_clock_source*source=&profile->sources[id];
		rpmh_clock*clock=&data->clocks[id];
		const void*aux=NULL;
		size_t aux_length=0;
		uint32_t address;
		uint8_t valid_state_mask;
		int peer;
		if(!source->resource)continue;
		if((r=qcom_cmd_db_read_addr(source->resource,&address))!=0){
			if(profile->clka_optional&&strncmp(source->resource,"clka",4)==0)
				continue;
			goto fail;
		}
		valid_state_mask=BIT(QCOM_RPMH_WAKE_ONLY_STATE)|BIT(QCOM_RPMH_ACTIVE_ONLY_STATE);
		if(!rpmh_clock_is_always_on(id))valid_state_mask|=BIT(QCOM_RPMH_SLEEP_STATE);
		*clock=(rpmh_clock){
			.owner=data,
			.source=source,
			.address=address+(source->type==RPMH_CLOCK_VRM?4U:0U),
			.valid_state_mask=valid_state_mask,
			.id=(uint8_t)id,
			.unit=1000,
		};
		strncpy(clock->name,rpmh_clock_names[id],sizeof(clock->name)-1);
		clock->hw=(clk_hw){
			.name=clock->name,
			.ops=source->type==RPMH_CLOCK_BCM?&rpmh_bcm_ops:&rpmh_clock_ops,
			.private=clock,
		};
		if(source->type!=RPMH_CLOCK_BCM){
			clock->hw.parents=&data->parent_hw;
			clock->hw.num_parents=1;
		}else if(qcom_cmd_db_read_aux_data(source->resource,&aux,&aux_length)==0&&aux_length>=4)
			clock->unit=rpmh_aux_le32(aux)*1000U;
		data->hws[id]=&clock->hw;
		peer=rpmh_clock_peer_id(id);
		if(peer>=0&&profile->sources[peer].resource)
			clock->peer=&data->clocks[peer];
	}
	if(profile->cxo_from_pad&&(r=rpmh_clock_init_cxo(data))!=0)goto fail;
	if((r=rpmh_clock_register(data))!=0)goto fail;
	dev_info(dev,"Qualcomm RPMh clock provider registered");
	return 0;
fail:
	if(!dev->remove_pending){
		clk_put(data->parent);
		data->parent=NULL;
	}
	return r;
}

int rpmh_clock_remove(device*dev){
	rpmh_clock_data*data=dev?dev->data:NULL;
	bool provider_registered;
	int r;
	if(unlikely(!data))return EINVAL;
	provider_registered=data->provider.registered;
	if(provider_registered&&(r=clk_provider_unregister(&data->provider))!=0)return r;
	if((r=clk_hw_bulk_unregister(data->hws,data->registered))!=0){
		if(provider_registered)(void)clk_provider_register(&data->provider);
		return r;
	}
	data->registered=0;
	clk_put(data->parent);
	memzero(data,sizeof(*data));
	return 0;
}

static driver rpmh_clock_driver={
	.id="qcom-rpmh-clock",
	.name="Qualcomm RPMh clocks",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(rpmh_clock_data),
	.probe=rpmh_clock_probe,
	.remove=rpmh_clock_remove,
	.of=(of_match*)rpmh_clock_of_match,
};

REGISTER_DRIVER(rpmh_clock_driver);

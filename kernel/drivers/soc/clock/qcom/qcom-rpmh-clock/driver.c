#include "rpmh-clock.h"

#define RPMH_DEFAULT_XO_RATE 38400000ULL

static uint32_t rpmh_aux_le32(const uint8_t*value){
	return (uint32_t)value[0]|((uint32_t)value[1]<<8)|
		((uint32_t)value[2]<<16)|((uint32_t)value[3]<<24);
}

clk_hw*rpmh_clock_binding_xlate(clk_provider*provider,const uint32_t*args,unsigned count){
	rpmh_clock_data*data=provider?provider->dev->data:NULL;
	uint32_t id;
	if(!data||!data->binding||count!=1||args[0]>=data->binding->count)return NULL;
	id=data->binding->ids[args[0]];
	return clk_provider_simple_xlate(provider,&id,1);
}

uint64_t rpmh_clock_fallback_rate(const rpmh_clock_profile*profile){
	return profile&&profile->xo_rate?profile->xo_rate:RPMH_DEFAULT_XO_RATE;
}

clk_hw*rpmh_clock_fallback_parent(rpmh_clock_data*data,const rpmh_clock_profile*profile){
	if(!data)return NULL;
	return clk_fixed_rate_init(&data->fixed_parent,"xo_board",rpmh_clock_fallback_rate(profile));
}

int rpmh_clock_setup_fixed(rpmh_clock_data*data,const rpmh_clock_profile*profile){
	if(unlikely(!data||!profile))return EINVAL;
	for(unsigned id=0;id<RPMH_CLOCK_COUNT;id++){
		const rpmh_clock_source*source=&profile->sources[id];
		rpmh_clock*clock=&data->clocks[id];
		int peer;
		if(source->type!=RPMH_CLOCK_FIXED)continue;
		if(!source->div||source->parent>=RPMH_CLOCK_COUNT||!data->hws[source->parent])
			return EINVAL;
		*clock=(rpmh_clock){
			.owner=data,
			.source=source,
			.id=(uint8_t)id,
		};
		snprintf(clock->name,sizeof(clock->name),"%s",rpmh_clock_names[id]);
		clock->hw=(clk_hw){
			.name=clock->name,
			.ops=&rpmh_fixed_ops,
			.parents=&data->hws[source->parent],
			.num_parents=1,
			.private=clock,
		};
		data->hws[id]=&clock->hw;
		peer=rpmh_clock_peer_id(id);
		if(peer>=0&&profile->sources[peer].type==RPMH_CLOCK_FIXED)
			clock->peer=&data->clocks[peer];
	}
	return 0;
}

static int rpmh_clock_unregister(rpmh_clock_data*data){
	int r;
	if(!data->registered_count)return 0;
	if((r=clk_hw_bulk_unregister(data->registered_hws,data->registered_count)))return r;
	data->registered_count=0;
	return 0;
}

static int rpmh_clock_register_all(rpmh_clock_data*data){
	int cleanup,r;
	for(unsigned id=0;id<RPMH_CLOCK_COUNT;id++)if(data->hws[id]){
		if((r=clk_hw_register(data->hws[id]))!=0){
			cleanup=rpmh_clock_unregister(data);
			if(cleanup){
				data->dev->remove_pending=true;
				return cleanup;
			}
			return r;
		}
		data->registered_hws[data->registered_count++]=data->hws[id];
	}
	return 0;
}

int rpmh_clock_register(rpmh_clock_data*data){
	int cleanup,r;
	if(unlikely(!data||!data->dev))return EINVAL;
	if(data->provider.registered)RET(EBUSY);
	if((r=rpmh_clock_register_all(data))!=0)return r;
	data->provider=(clk_provider){
		.dev=data->dev,
		.clocks=data->hws,
		.num_clocks=RPMH_CLOCK_COUNT,
		.clock_cells=1,
		.xlate=data->binding?rpmh_clock_binding_xlate:clk_provider_simple_xlate,
	};
	if((r=clk_provider_register(&data->provider))==0)return 0;
	cleanup=rpmh_clock_unregister(data);
	if(cleanup){
		data->dev->remove_pending=true;
		return cleanup;
	}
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
	if(!data->parent&&profile->xo_board_required){
		data->parent=clk_get_by_name(dev,"xo_board");
		if(!data->parent)return EPROBE_DEFER;
	}
	if(data->parent)data->parent_hw=data->parent->hw;
	else data->parent_hw=rpmh_clock_fallback_parent(data,profile);
	if(!data->parent_hw)return errno?:EINVAL;
	for(unsigned id=0;id<RPMH_CLOCK_COUNT;id++){
		const rpmh_clock_source*source=&profile->sources[id];
		rpmh_clock*clock=&data->clocks[id];
		const void*aux=NULL;
		size_t aux_length=0;
		uint32_t address;
		int peer;
		if(source->type==RPMH_CLOCK_FIXED||!source->resource)continue;
		if((r=qcom_cmd_db_read_addr(source->resource,&address))!=0){
			if(profile->clka_optional&&strncmp(source->resource,"clka",4)==0)
				continue;
			goto fail;
		}
		*clock=(rpmh_clock){
			.owner=data,
			.source=source,
			.address=address+(source->type==RPMH_CLOCK_VRM?4U:0U),
			.valid_state_mask=rpmh_clock_state_mask(id),
			.id=(uint8_t)id,
			.unit=1000,
		};
		snprintf(clock->name,sizeof(clock->name),"%s",rpmh_clock_names[id]);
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
	if((r=rpmh_clock_setup_fixed(data,profile))!=0)goto fail;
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
	if((r=rpmh_clock_unregister(data))!=0){
		if(provider_registered)(void)clk_provider_register(&data->provider);
		return r;
	}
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

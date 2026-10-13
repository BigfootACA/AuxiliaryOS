#include "controller.h"

static unsigned rk_count_branches(
	const struct rockchip_clk_branch*branches,unsigned count
){
	unsigned i,total=count;
	for(i=0;i<count;i++)if(branches[i].child)total++;
	return total;
}

static unsigned rk_count_branch_groups(
	const rk_branch_group*groups,unsigned count
){
	unsigned i,total=0;
	for(i=0;i<count;i++)
		total+=rk_count_branches(groups[i].branches,groups[i].count);
	return total;
}

static int rk_clock_init_common(
	rk_cru*d,rk_clock*c,const char*name,const char*const*parents,
	unsigned num_parents,const clk_ops*ops,unsigned flags
){
	unsigned i;
	if(unlikely(!d||!c||!name||!ops||!parents||!num_parents))return EINVAL;
	c->cru=d;
	c->hw=(clk_hw){
		.name=name,
		.ops=ops,
		.flags=flags,
		.private=c,
		.num_parents=num_parents,
	};
	mutex_init(&c->rate_lock,name);
	if(!(c->hw.parents=zalloc(sizeof(*c->hw.parents)*num_parents)))return ENOMEM;
	for(i=0;i<num_parents;i++)c->hw.parents[i]=clk_hw_get_by_name(parents[i]);
	return 0;
}

static int rk_publish(rk_cru*d,rk_clock*c,unsigned id,bool publish){
	int r;
	if((r=clk_hw_register(&c->hw))!=0)return r;
	c->registered=true;
	d->registered_hws[d->registered_count++]=&c->hw;
	if(!publish)return 0;
	if(unlikely(id>=d->soc->num_clocks))return EINVAL;
	/* Linux tables intentionally reuse some IDs; the last branch is public. */
	d->hws[id]=&c->hw;
	return 0;
}

static int rk_register_pll(rk_cru*d,const struct rockchip_pll_clock*p){
	rk_clock*c;
	int r;
	if(unlikely(d->clock_used>=d->clock_count))return EOVERFLOW;
	c=&d->clocks[d->clock_used++],c->kind=RK_CLOCK_PLL,c->pll=p;
	while(p->rate_table&&p->rate_table[c->pll_rate_count].rate)
		c->pll_rate_count++;
	r=rk_clock_init_common(d,c,p->name,p->parent_names,p->num_parents,&rk_pll_ops,(unsigned)p->flags);
	if(r)return r;
	return rk_publish(d,c,p->id,true);
}

static int rk_register_cpu(rk_cru*d,const rk_cpu_clock_desc*cpu){
	rk_clock*c;
	clk_hw*alt_hw;
	clk alt={0};
	int r;
	if(unlikely(d->clock_used>=d->clock_count))return EOVERFLOW;
	c=&d->clocks[d->clock_used++],c->kind=RK_CLOCK_CPU,c->cpu=cpu;
	r=rk_clock_init_common(d,c,cpu->name,cpu->parent_names,cpu->num_parents,&rk_cpu_ops,0);
	if(r)return r;
	if((r=rk_publish(d,c,cpu->id,true))!=0)return r;
	alt_hw=rk_resolve_parent(c,cpu->reg_data->mux_core_alt);
	if(!alt_hw)return EPROBE_DEFER;
	alt.hw=alt_hw,alt.consumer=d->dev;
	if((r=clk_prepare_enable(&alt))!=0)return r;
	c->held_parent=true;
	return 0;
}

static int rk_register_branch(
	rk_cru*d,const struct rockchip_clk_branch*branch
){
	rk_clock*c;
	unsigned flags;
	int r;
	if(unlikely(d->clock_used>=d->clock_count))return EOVERFLOW;
	c=&d->clocks[d->clock_used++],c->kind=RK_CLOCK_BRANCH,c->branch=branch;
	flags=(unsigned)branch->flags;
	if(branch->branch_type==branch_gate||branch->branch_type==branch_linked_gate)flags|=CLK_SET_RATE_PARENT;
	r=rk_clock_init_common(d,c,branch->name,branch->parent_names,branch->num_parents,&rk_branch_ops,flags);
	if(r)return r;
	return rk_publish(d,c,branch->id,branch->id!=0);
}

static int rk_register_branch_list(
	rk_cru*d,const struct rockchip_clk_branch*branches,unsigned count
){
	unsigned i;
	int r;
	for(i=0;i<count;i++){
		if((r=rk_register_branch(d,&branches[i]))!=0)return r;
		if(branches[i].child&&(r=rk_register_branch(d,branches[i].child))!=0)return r;
	}
	return 0;
}

static int rk_register_branch_groups(
	rk_cru*d,const rk_branch_group*groups,unsigned count
){
	unsigned i;
	int r;
	for(i=0;i<count;i++)
		if((r=rk_register_branch_list(d,groups[i].branches,groups[i].count))!=0)return r;
	return 0;
}

static int rk_reset_location(
	rk_cru*d,uint32_t id,uint32_t*offset,unsigned*bit
){
	uint32_t encoded;
	int r;
	if(unlikely(!d||!offset||!bit||id>=d->soc->reset_count))return EINVAL;
	if(d->soc->reset_lookup){
		if((r=d->soc->reset_lookup(id,&encoded))!=0)return r;
	}else if(d->soc->reset_lut){
		if(id>=d->soc->reset_lut_count)return EINVAL;
		encoded=(uint32_t)d->soc->reset_lut[id];
		if(!encoded)return EINVAL;
	}else encoded=id;
	*offset=d->soc->reset_base+(encoded/16)*4;
	*bit=encoded%16;
	return rk_offset_valid(d,*offset)?0:ERANGE;
}

static int rk_reset_update(
	reset_controller*controller,uint32_t id,bool asserted
){
	rk_cru*d=controller?controller->private:NULL;
	uint32_t offset;
	unsigned bit;
	int r;
	if((r=rk_reset_location(d,id,&offset,&bit))!=0)return r;
	return rk_field_write(d,false,offset,bit,1,asserted?1:0,true);
}

static int rk_reset_assert(reset_controller*controller,uint32_t id){
	return rk_reset_update(controller,id,true);
}

static int rk_reset_deassert(reset_controller*controller,uint32_t id){
	return rk_reset_update(controller,id,false);
}

static int rk_reset_status(reset_controller*controller,uint32_t id){
	rk_cru*d=controller?controller->private:NULL;
	uint32_t offset,value;
	unsigned bit;
	int r;
	if((r=rk_reset_location(d,id,&offset,&bit))!=0)return r;
	if((r=rk_read(d,false,offset,&value))!=0)return r;
	return !!(value&BIT(bit));
}

static const reset_controller_ops rk_reset_ops={
	.assert_reset=rk_reset_assert,
	.deassert_reset=rk_reset_deassert,
	.status=rk_reset_status,
};

static void rk_release_clocks(rk_cru*d){
	unsigned i;
	bool provider_registered,reset_registered;
	int r;
	if(!d)return;
	provider_registered=d->provider.registered;
	reset_registered=d->resets.registered;
	if(reset_registered&&(r=reset_controller_unregister(&d->resets))!=0)return;
	if(provider_registered&&(r=clk_provider_unregister(&d->provider))!=0){
		if(reset_registered)(void)reset_controller_register(&d->resets);
		return;
	}
	if(d->registered_count&&(r=clk_hw_bulk_unregister(d->registered_hws,d->registered_count))!=0){
		if(provider_registered)(void)clk_provider_register(&d->provider);
		if(reset_registered)(void)reset_controller_register(&d->resets);
		return;
	}
	d->registered_count=0;
	for(i=d->clock_used;i>0;i--){
		rk_clock*c=&d->clocks[i-1];
		if(c->held_parent){
			clk held={
				.hw=rk_resolve_parent(c,c->cpu->reg_data->mux_core_alt),
				.consumer=d->dev,
			};
			if(held.hw)clk_disable_unprepare(&held);
		}
		free(c->hw.parents);
	}
	free(d->registered_hws),free(d->hws),free(d->clocks);
	d->registered_hws=NULL;
	d->hws=NULL,d->clocks=NULL,d->clock_used=0,d->clock_count=0;
}

static void rk_enable_critical(rk_cru*d){
	unsigned i,j;
	for(i=0;i<d->clock_used;i++){
		rk_clock*c=&d->clocks[i];
		bool critical=!!(c->hw.flags&CLK_IS_CRITICAL);
		for(j=0;!critical&&j<d->soc->critical_clock_count;j++)
			critical=strcmp(c->hw.name,d->soc->critical_clocks[j])==0;
		if(critical){
			clk clock={.hw=&c->hw,.consumer=d->dev};
			int r=clk_prepare_enable(&clock);
			if(r)dev_warn(d->dev,"failed to enable critical clock %s: %d",c->hw.name,r);
		}
	}
}

int rk_cru_probe(device*dev,const rk_soc_data*soc){
	rk_cru*d;
	unsigned i;
	bool invalid;
	int r;
	if(unlikely(!dev||!soc))RET(ENODEV);
	d=dev->data;
	invalid=!d||!dev->res||dev->res->length<soc->minimum_size;
	if(unlikely(invalid))RET(ENODEV);
	d->dev=dev,d->soc=soc,d->base=dev->res->base,d->length=dev->res->length;
	spinlock_init(&d->lock);
	errno=0;
	d->grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,grf");
	if(!d->grf&&errno==EPROBE_DEFER)return EPROBE_DEFER;
	d->clock_count=soc->pll_count+soc->cpu_clock_count+
		rk_count_branches(soc->branches,soc->branch_count)+
		rk_count_branches(soc->late_branches,soc->late_branch_count)+
		rk_count_branch_groups(soc->branch_groups,soc->branch_group_count)+
		rk_count_branch_groups(soc->late_branch_groups,soc->late_branch_group_count);
	d->clocks=zalloc(sizeof(*d->clocks)*d->clock_count);
	d->registered_hws=zalloc(sizeof(*d->registered_hws)*d->clock_count);
	d->hws=zalloc(sizeof(*d->hws)*soc->num_clocks);
	if(!d->clocks||!d->registered_hws||!d->hws){
		rk_release_clocks(d);
		RET(ENOMEM);
	}
	for(i=0;i<soc->pll_count;i++)
		if((r=rk_register_pll(d,&soc->plls[i]))!=0)goto fail;
	for(i=0;i<soc->cpu_clock_count;i++)
		if((r=rk_register_cpu(d,&soc->cpu_clocks[i]))!=0)goto fail;
	if((r=rk_register_branch_list(d,soc->branches,soc->branch_count))!=0)
		goto fail;
	if((r=rk_register_branch_groups(d,soc->branch_groups,soc->branch_group_count))!=0)goto fail;
	if((r=rk_register_branch_list(d,soc->late_branches,soc->late_branch_count))!=0)goto fail;
	if((r=rk_register_branch_groups(d,soc->late_branch_groups,soc->late_branch_group_count))!=0)goto fail;
	d->provider=(clk_provider){
		.dev=dev,
		.clocks=d->hws,
		.num_clocks=soc->num_clocks,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	if((r=clk_provider_register(&d->provider))!=0)goto fail;
	if(soc->reset_count){
		d->resets=(reset_controller){
			.dev=dev,
			.ops=&rk_reset_ops,
			.count=soc->reset_count,
			.private=d,
		};
		if((r=reset_controller_register(&d->resets))!=0)goto fail;
	}
	rk_enable_critical(d);
	dev_info(dev,"Rockchip CRU: %u clocks, %u resets",soc->num_clocks,soc->reset_count);
	return 0;
fail:
	rk_release_clocks(d);
	return r;
}

static rk_cru*rk_from_device(device*dev){
	return dev&&dev->data?(rk_cru*)dev->data:NULL;
}

static clk_hw*rk_clock_by_id(device*dev,uint64_t id){
	rk_cru*d=rk_from_device(dev);
	if(!d||id>=d->soc->num_clocks)return NULL;
	return d->hws[id];
}

static int rk_legacy_enable(device*dev,uint64_t id){
	clk clock={.hw=rk_clock_by_id(dev,id),.consumer=dev};
	if(clock.hw)return clk_prepare_enable(&clock);
	return ENOENT;
}

static int rk_legacy_disable(device*dev,uint64_t id){
	clk clock={.hw=rk_clock_by_id(dev,id),.consumer=dev};
	if(!clock.hw)return ENOENT;
	clk_disable_unprepare(&clock);
	return 0;
}

static int rk_legacy_get_rate(device*dev,uint64_t id,uint64_t*out){
	clk clock={.hw=rk_clock_by_id(dev,id),.consumer=dev};
	if(unlikely(!out||!clock.hw))return EINVAL;
	*out=clk_get_rate(&clock);
	return 0;
}

static int rk_legacy_set_rate(device*dev,uint64_t id,uint64_t rate){
	clk clock={.hw=rk_clock_by_id(dev,id),.consumer=dev};
	if(clock.hw)return clk_set_rate(&clock,rate);
	return ENOENT;
}

static const char*rk_legacy_get_name(device*dev,uint64_t id){
	clk_hw*hw=rk_clock_by_id(dev,id);
	return hw?hw->name:NULL;
}

static int rk_legacy_lookup(device*dev,const char*name,uint64_t*id){
	rk_cru*d=rk_from_device(dev);
	unsigned i;
	if(unlikely(!d||!name||!id))return EINVAL;
	for(i=0;i<d->soc->num_clocks;i++)if(d->hws[i]&&strcmp(d->hws[i]->name,name)==0){
		*id=i;
		return 0;
	}
	return ENOENT;
}

static int rk_driver_probe(device*dev){
	const rk_soc_data*soc=dev&&dev->of.match?dev->of.match->data:NULL;
	return rk_cru_probe(dev,soc);
}

static int rk_driver_remove(device*dev){
	rk_cru*d=rk_from_device(dev);
	unsigned i;
	bool provider_registered,reset_registered;
	int r;
	if(unlikely(!d||!d->clocks))return EINVAL;
	for(i=0;i<d->clock_used;i++)if(d->clocks[i].registered){
		if(d->clocks[i].hw.prepare_count||d->clocks[i].hw.enable_count){
			return EBUSY;
		}
	}
	provider_registered=d->provider.registered;
	reset_registered=d->resets.registered;
	if(reset_registered&&(r=reset_controller_unregister(&d->resets))!=0)
		goto out;
	if(provider_registered&&(r=clk_provider_unregister(&d->provider))!=0){
		if(reset_registered)(void)reset_controller_register(&d->resets);
		goto out;
	}
	if((r=clk_hw_bulk_unregister(d->registered_hws,d->registered_count))!=0){
		if(provider_registered)(void)clk_provider_register(&d->provider);
		if(reset_registered)(void)reset_controller_register(&d->resets);
		goto out;
	}
	for(i=d->clock_used;i>0;i--){
		rk_clock*c=&d->clocks[i-1U];
		if(c->held_parent){
			clk held={
				.hw=rk_resolve_parent(c,c->cpu->reg_data->mux_core_alt),
				.consumer=d->dev,
			};
			if(held.hw)clk_disable_unprepare(&held);
		}
		free(c->hw.parents);
	}
	free(d->registered_hws),free(d->hws),free(d->clocks);
	d->registered_hws=NULL,d->registered_count=0;
	d->hws=NULL,d->clocks=NULL,d->clock_used=0,d->clock_count=0;
	r=0;
out:
	return r;
}

static of_match rk_cru_of_match[]={
	{"rockchip,rk3399-cru",&rk3399_cru_data},
	{"rockchip,rk3399-pmucru",&rk3399_pmucru_data},
	{"rockchip,rk3568-cru",&rk3568_cru_data},
	{"rockchip,rk3568-pmucru",&rk3568_pmucru_data},
	{"rockchip,rk3588-cru",&rk3588_cru_data},
	{NULL,NULL},
};

static clock_driver rk_cru_driver={
	.driver={
		.id="rockchip-cru",
		.name="Rockchip CRU clock/reset controller",
		.type=DRIVER_CLOCK,
		.data_size=sizeof(rk_cru),
		.probe=rk_driver_probe,
		.remove=rk_driver_remove,
		.of=rk_cru_of_match,
		.features={
			.mmio=true,
			.translatable=true,
		},
	},
	.enable=rk_legacy_enable,
	.disable=rk_legacy_disable,
	.get_rate=rk_legacy_get_rate,
	.set_rate=rk_legacy_set_rate,
	.get_name=rk_legacy_get_name,
	.lookup=rk_legacy_lookup,
};

REGISTER_DRIVER(rk_cru_driver);

#include "ccu-core.h"

static void ccu_release_externals(sunxi_ccu_data*d){
	for(unsigned i=0;i<d->soc->external_count;i++){
		clk_put(d->externals[i]);
		d->externals[i]=NULL;
	}
}

static void ccu_free_clocks(sunxi_ccu_data*d){
	free(d->provider_hws),free(d->hws),free(d->clocks);
	d->provider_hws=NULL,d->hws=NULL,d->clocks=NULL;
	d->registered_clocks=0;
}

int sunxi_ccu_probe(device*dev,const sunxi_ccu_soc*soc){
	sunxi_ccu_data*d;
	const sunxi_ccu_clock_desc*desc;
	unsigned i,j;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!soc||!soc->clocks||!soc->clock_count||!dev->res||dev->res->length<soc->reg_size))RET(ENODEV);
	d->dev=dev,d->soc=soc,d->base=dev->res->base;
	spinlock_init(&d->lock);
	for(i=0;i<soc->external_count;i++){
		if(!(d->externals[i]=clk_get(dev,soc->external_names[i]))){
			r=errno?:EPROBE_DEFER;
			goto fail_external;
		}
	}
	d->clocks=zalloc(soc->clock_count*sizeof(*d->clocks));
	d->hws=zalloc(soc->clock_count*sizeof(*d->hws));
	d->provider_hws=zalloc(soc->clock_count*sizeof(*d->provider_hws));
	if(!d->clocks||!d->hws||!d->provider_hws){
		r=ENOMEM;
		goto fail_clocks;
	}
	for(i=0;i<soc->clock_count;i++){
		desc=&soc->clocks[i];
		if(soc->clock_overrides&&soc->clock_overrides[i].name)
			desc=&soc->clock_overrides[i];
		if(unlikely(!desc->name||!desc->parent_count||desc->parent_count>SUNXI_CCU_MAX_PARENTS)){
			r=EINVAL;
			goto fail_clocks;
		}
		d->clocks[i]=(sunxi_ccu_clock){
			.data=d,
			.desc=desc,
		};
		d->clocks[i].hw=(clk_hw){
			.name=desc->name,
			.ops=&ccu_clock_ops,
			.private=&d->clocks[i],
			.parents=d->clocks[i].parents,
			.num_parents=desc->parent_count,
			.flags=(desc->flags&SUNXI_CCU_SET_RATE_PARENT)?CLK_SET_RATE_PARENT:0,
		};
		d->hws[i]=&d->clocks[i].hw;
		if(!soc->clock_exported||soc->clock_exported[i])
			d->provider_hws[i]=d->hws[i];
	}
	for(i=0;i<soc->clock_count;i++)for(j=0;j<d->clocks[i].desc->parent_count;j++){
		d->clocks[i].parents[j]=ccu_parent(d,d->clocks[i].desc->parents[j]);
		if(!d->clocks[i].parents[j]){
			r=EINVAL;
			goto fail_clocks;
		}
	}
	if(soc->init&&(r=soc->init(d))!=0)goto fail_clocks;
	for(i=0;i<soc->clock_count;i++){
		if((r=clk_hw_register(d->hws[i]))!=0)goto fail_register;
		d->registered_clocks++;
		if(d->clocks[i].desc->flags&SUNXI_CCU_CRITICAL)
			(void)ccu_clock_enable(d->hws[i]);
	}
	d->provider=(clk_provider){
		.dev=dev,
		.clocks=d->provider_hws,
		.num_clocks=soc->clock_count,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	if((r=clk_provider_register(&d->provider))!=0)goto fail_register;
	d->provider_registered=true;
	if(soc->resets&&soc->reset_count){
		d->reset=(reset_controller){
			.dev=dev,
			.ops=&ccu_reset_ops,
			.count=soc->reset_count,
			.private=d,
		};
		if((r=reset_controller_register(&d->reset))!=0)goto fail_provider;
		d->reset_registered=true;
	}
	dev_info(dev,"Allwinner CCU: %u clocks, %u resets",soc->clock_count,soc->reset_count);
	return 0;
fail_provider:
	(void)clk_provider_unregister(&d->provider);
	d->provider_registered=false;
fail_register:
	if(d->registered_clocks)
		(void)clk_hw_bulk_unregister(d->hws,d->registered_clocks);
fail_clocks:
	ccu_free_clocks(d);
fail_external:
	ccu_release_externals(d);
	return r;
}

int sunxi_ccu_remove(device*dev){
	sunxi_ccu_data*d=dev?dev->data:NULL;
	int r;
	if(unlikely(!d||!d->soc))RET(EINVAL);
	if(d->reset_registered){
		if((r=reset_controller_unregister(&d->reset))!=0)return r;
		d->reset_registered=false;
	}
	if(d->provider_registered){
		if((r=clk_provider_unregister(&d->provider))!=0){
				if(d->soc->resets&&d->soc->reset_count&&reset_controller_register(&d->reset)==0)d->reset_registered=true;
			return r;
		}
		d->provider_registered=false;
	}
	if((r=clk_hw_bulk_unregister(d->hws,d->registered_clocks))!=0){
		if(clk_provider_register(&d->provider)==0)d->provider_registered=true;
		if(d->soc->resets&&d->soc->reset_count&&reset_controller_register(&d->reset)==0)d->reset_registered=true;
		return r;
	}
	ccu_free_clocks(d);
	ccu_release_externals(d);
	d->soc=NULL,d->dev=NULL;
	return 0;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner A10 and suniv DMA resource lifecycle and registration. */

#include "sun4i-dma.h"

static int sun4i_release(sun4i_dma*d){
	int r;
	uintn_t flags;
	if(!d)return 0;
	flags=spinlock_lock_irqsave(&d->lock);
	d->removing=true;
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(d->engine.registered&&(r=dma_unregister_device(&d->engine))!=0){
		flags=spinlock_lock_irqsave(&d->lock);
		d->removing=false;
		spinlock_unlock_irqrestore(&d->lock,flags);
		return r;
	}
	sun4i_mask_hardware(d);
	if(d->irq_registered){
		if(d->irq_enabled){
			irq_disable(d->irq);
			d->irq_enabled=false;
		}
		r=irq_unregister_handler(d->irq,sun4i_irq_handler,d);
		if(r&&r!=ENOENT)return r;
		d->irq_registered=false;
	}
	if(d->vchans)for(unsigned i=0;i<d->vchan_count;i++){
		sun4i_dma_desc*discard=NULL;
		sun4i_dma_desc*tail=NULL;
		sun4i_dma_desc*desc;
		if((desc=d->vchans[i].active)!=NULL)
			sun4i_desc_append(&discard,&tail,desc);
		while((desc=sun4i_desc_pop(&d->vchans[i].pending_head,&d->vchans[i].pending_tail))!=NULL)
			sun4i_desc_append(&discard,&tail,desc);
		d->vchans[i].active=NULL;
		sun4i_free_list(discard,false);
	}
	free(d->engine.channels);
	d->engine.channels=NULL;
	free(d->vchans);
	d->vchans=NULL;
	free(d->pchans);
	d->pchans=NULL;
	if(d->clock){
		if(d->clock_enabled)clk_disable_unprepare(d->clock);
		clk_put(d->clock);
		d->clock=NULL;
		d->clock_enabled=false;
	}
	if(d->reset){
		if(d->reset_deasserted)(void)reset_control_assert(d->reset);
		reset_control_put(d->reset);
		d->reset=NULL;
		d->reset_deasserted=false;
	}
	return 0;
}

static int sun4i_probe(device*dev){
	sun4i_dma*d;
	const sun4i_dma_config*cfg;
	size_t needed;
	unsigned p=0;
	int r;
	if(!dev)return ENODEV;
	d=dev->data;
	if(unlikely(!d||!dev->of.match||!dev->of.match->data||!dev->res||dev->res->base>UINTPTR_MAX||dev->res->length>SIZE_MAX))return ENODEV;
	cfg=dev->of.match->data;
	memzero(d,sizeof(*d));
	d->dev=dev;
	d->cfg=cfg;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->size=(size_t)dev->res->length;
	d->pchan_count=cfg->ndma_channels+cfg->ddma_channels;
	d->vchan_count=cfg->ndma_vchans+cfg->ddma_vchans;
	if(!d->pchan_count||d->pchan_count>SUN4I_MAX_PCHANS||!d->vchan_count||d->vchan_count>SUN4I_MAX_VCHANS)return EINVAL;
	needed=SUN4I_DDMA_BASE(cfg->ddma_channels-1U)+SUN4I_DDMA_PARA+sizeof(uint32_t);
	if(d->size<needed||needed-1U>UINTPTR_MAX-dev->res->base)return ERANGE;
	spinlock_init(&d->lock);
	d->clock=clk_get(dev,NULL);
	if(!d->clock){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(cfg->has_reset){
		d->reset=reset_control_get(dev,NULL);
		if(!d->reset){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=reset_control_deassert(d->reset))!=0)goto fail;
		d->reset_deasserted=true;
	}
	if((r=clk_prepare_enable(d->clock))!=0)goto fail;
	d->clock_enabled=true;
	d->pchans=zalloc((size_t)d->pchan_count*sizeof(*d->pchans));
	d->vchans=zalloc((size_t)d->vchan_count*sizeof(*d->vchans));
	d->engine.channels=zalloc((size_t)d->vchan_count*sizeof(*d->engine.channels));
	if(unlikely(!d->pchans||!d->vchans||!d->engine.channels)){
		r=ENOMEM;
		goto fail;
	}
	for(unsigned i=0;i<cfg->ndma_channels;i++,p++)
		d->pchans[p].offset=SUN4I_NDMA_BASE(i);
	for(unsigned i=0;i<cfg->ddma_channels;i++,p++){
		d->pchans[p].offset=SUN4I_DDMA_BASE(i);
		d->pchans[p].dedicated=true;
	}
	for(unsigned i=0;i<d->vchan_count;i++){
		dma_chan*chan=&d->engine.channels[i];
		sun4i_dma_chan*state=&d->vchans[i];
		chan->dev=dev;
		chan->name="sun4i-dma";
		chan->private=state;
		state->controller=d;
		state->chan=chan;
		state->pchan=UINT_MAX;
	}
	d->engine=(dma_device){
		.name=dev->id,
		.dev=dev,
		.channels=d->engine.channels,
		.channel_count=d->vchan_count,
		.ops=&sun4i_dma_ops,
		.of_xlate=sun4i_xlate,
	};
	sun4i_mask_hardware(d);
	if((r=of_irq_get(&dev->of,0,&d->irq,&d->irq_type))!=0)goto fail;
	if((r=irq_register(d->irq,sun4i_irq_handler,d,"sun4i-dma"))!=0)goto fail;
	d->irq_registered=true;
	if((r=irq_set_type(d->irq,d->irq_type))!=0)goto fail;
	irq_disable(d->irq);
	if((r=dma_register_device(&d->engine))!=0)goto fail;
	sun4i_mask_hardware(d);
	irq_enable(d->irq);
	d->irq_enabled=true;
	dev_info(dev,"Allwinner legacy DMA: %u NDMA + %u DDMA, %u virtual channels",cfg->ndma_channels,cfg->ddma_channels,d->vchan_count);
	return 0;
fail:
	{
		int cleanup=sun4i_release(d);
		if(cleanup)return cleanup;
	}
	return r;
}

static int sun4i_remove(device*dev){
	sun4i_dma*d=dev?dev->data:NULL;
	if(!d)return EINVAL;
	return sun4i_release(d);
}

static const sun4i_dma_config sun4i_a10={
	.ndma_channels=8,
	.ndma_vchans=57,
	.ddma_channels=8,
	.ddma_vchans=21,
	.ndma_limit=32,
	.ddma_limit=32,
	.ndma_sdram=0x16,
	.ddma_sdram=1,
	.max_burst=8,
};

static const sun4i_dma_config suniv_f1c100s={
	.ndma_channels=4,
	.ndma_vchans=47,
	.ddma_channels=4,
	.ddma_vchans=10,
	.ndma_limit=24,
	.ddma_limit=10,
	.ndma_sdram=0x11,
	.ddma_sdram=1,
	.max_burst=4,
	.suniv_widths=true,
	.has_reset=true,
};

static const of_match sun4i_dma_matches[]={
	{"allwinner,sun4i-a10-dma",&sun4i_a10},
	{"allwinner,suniv-f1c100s-dma",&suniv_f1c100s},
	{NULL,NULL},
};

static driver sun4i_dma_driver={
	.id="sun4i-dma",
	.name="Allwinner A10 and suniv DMA Controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun4i_dma),
	.of=(of_match*)sun4i_dma_matches,
	.probe=sun4i_probe,
	.remove=sun4i_remove,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sun4i_dma_driver);

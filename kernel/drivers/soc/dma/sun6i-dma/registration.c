/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner A31 and later DMA resource lifecycle and SoC registration. */

#include "sun6i-dma.h"

static int sun6i_release(sun6i_dma*d){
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
	sun6i_mask_hardware(d);
	if(d->irq_registered){
		if(d->irq_enabled){
			irq_disable(d->irq);
			d->irq_enabled=false;
		}
		r=irq_unregister_handler(d->irq,sun6i_dma_irq_handler,d);
		if(r&&r!=ENOENT)return r;
		d->irq_registered=false;
	}
	if(d->vchans)for(unsigned i=0;i<d->vchan_count;i++){
		sun6i_dma_desc*discard=NULL;
		sun6i_dma_desc*tail=NULL;
		sun6i_dma_desc*desc;
		if((desc=d->vchans[i].active)!=NULL)
			sun6i_desc_append(&discard,&tail,desc);
		while((desc=sun6i_desc_pop(&d->vchans[i].pending_head,&d->vchans[i].pending_tail))!=NULL)
			sun6i_desc_append(&discard,&tail,desc);
		d->vchans[i].active=NULL;
		sun6i_free_list(discard);
	}
	(void)cancel_work_sync(&d->retire_work);
	sun6i_free_list(d->retired);
	d->retired=NULL;
	free(d->engine.channels);
	d->engine.channels=NULL;
	free(d->vchans);
	d->vchans=NULL;
	free(d->pchans);
	d->pchans=NULL;
	if(d->mbus_clock){
		if(d->mbus_enabled)clk_disable_unprepare(d->mbus_clock);
		clk_put(d->mbus_clock);
		d->mbus_clock=NULL;
		d->mbus_enabled=false;
	}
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

static int sun6i_read_counts(sun6i_dma*d){
	uint32_t value;
	int r=of_read_u32(&d->dev->of,"dma-channels",&value);
	if(r){
		if(!d->cfg->channels)return r;
		value=d->cfg->channels;
	}
	if(!value||value>SUN6I_MAX_PCHANS||(d->cfg->channels&&value>d->cfg->channels))return EINVAL;
	d->pchan_count=value;
	r=of_read_u32(&d->dev->of,"dma-requests",&value);
	if(r)value=d->cfg->requests?:31U;
	if(value>d->cfg->max_drq||(d->cfg->requests&&value>d->cfg->requests))return EINVAL;
	d->max_request=value;
	d->vchan_count=d->cfg->vchans;
	if(!d->vchan_count){
		if(d->max_request>=(SUN6I_MAX_VCHANS/2U))return EOVERFLOW;
		d->vchan_count=2U*(d->max_request+1U);
	}
	if(!d->vchan_count||d->vchan_count>SUN6I_MAX_VCHANS)return EINVAL;
	d->irq_groups=(d->pchan_count+SUN6I_IRQ_CHANNELS-1U)/SUN6I_IRQ_CHANNELS;
	return 0;
}

static int sun6i_probe(device*dev){
	sun6i_dma*d;
	const sun6i_dma_config*cfg;
	size_t needed;
	int r;
	if(!dev)return ENODEV;
	d=dev->data;
	if(unlikely(!d||!dev->of.match||!dev->of.match->data||!dev->res||dev->res->base>UINTPTR_MAX||dev->res->length>SIZE_MAX))return ENODEV;
	cfg=dev->of.match->data;
	memzero(d,sizeof(*d));
	d->cfg=cfg;
	d->dev=dev;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->size=(size_t)dev->res->length;
	spinlock_init(&d->lock);
	INIT_WORK(&d->retire_work,sun6i_retire_work);
	if((r=sun6i_read_counts(d))!=0)goto fail;
	needed=SUN6I_CHAN_BASE+(size_t)(d->pchan_count-1U)*SUN6I_CHAN_STRIDE+SUN6I_CHAN_CURRENT_PARA+sizeof(uint32_t);
	if(d->size<needed||needed-1U>UINTPTR_MAX-dev->res->base){
		r=ERANGE;
		goto fail;
	}
	d->clock=clk_get(dev,NULL);
	if(!d->clock){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(d->cfg->mbus_clock){
		d->mbus_clock=clk_get(dev,"mbus");
		if(!d->mbus_clock){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	d->reset=reset_control_get(dev,NULL);
	if(!d->reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=reset_control_deassert(d->reset))!=0)goto fail;
	d->reset_deasserted=true;
	if((r=clk_prepare_enable(d->clock))!=0)goto fail;
	d->clock_enabled=true;
	if(d->mbus_clock){
		if((r=clk_prepare_enable(d->mbus_clock))!=0)goto fail;
		d->mbus_enabled=true;
	}
	d->pchans=zalloc((size_t)d->pchan_count*sizeof(*d->pchans));
	d->vchans=zalloc((size_t)d->vchan_count*sizeof(*d->vchans));
	d->engine.channels=zalloc((size_t)d->vchan_count*sizeof(*d->engine.channels));
	if(unlikely(!d->pchans||!d->vchans||!d->engine.channels)){
		r=ENOMEM;
		goto fail;
	}
	for(unsigned i=0;i<d->vchan_count;i++){
		dma_chan*chan=&d->engine.channels[i];
		sun6i_dma_chan*state=&d->vchans[i];
		chan->dev=dev;
		chan->name="sun6i-dma";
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
		.ops=&sun6i_dma_ops,
		.of_xlate=sun6i_xlate,
	};
	sun6i_mask_hardware(d);
	if(d->cfg->autogate)sun6i_write(d,d->cfg->autogate,sun6i_read(d,d->cfg->autogate)|SUN6I_AUTOGATE_ENABLE);
	if((r=of_irq_get(&dev->of,0,&d->irq,&d->irq_type))!=0)goto fail;
	if((r=irq_register(d->irq,sun6i_dma_irq_handler,d,"sun6i-dma"))!=0)
		goto fail;
	d->irq_registered=true;
	if((r=irq_set_type(d->irq,d->irq_type))!=0)goto fail;
	irq_disable(d->irq);
	if((r=dma_register_device(&d->engine))!=0)goto fail;
	sun6i_mask_hardware(d);
	irq_enable(d->irq);
	d->irq_enabled=true;
	dev_info(
		dev,
		"Allwinner DMA: %u physical, %u virtual channels, DRQ 0-%u%s%s",
		d->pchan_count,d->vchan_count,d->max_request,
		d->cfg->high_addr?", 34-bit":"",d->cfg->mbus_clock?", MBUS clock":""
	);
	return 0;
fail:
	{
		int cleanup=sun6i_release(d);
		if(cleanup)return cleanup;
	}
	return r;
}

static int sun6i_remove(device*dev){
	sun6i_dma*d=dev?dev->data:NULL;
	if(!d)return EINVAL;
	return sun6i_release(d);
}

#define SUN6I_WIDTHS_32 (BIT(DMA_SLAVE_BUSWIDTH_1_BYTE)|\
	BIT(DMA_SLAVE_BUSWIDTH_2_BYTES)|BIT(DMA_SLAVE_BUSWIDTH_4_BYTES))
#define SUN6I_WIDTHS_64 (SUN6I_WIDTHS_32|BIT(DMA_SLAVE_BUSWIDTH_8_BYTES))
#define SUN6I_BURSTS_OLD (BIT(1)|BIT(8))
#define SUN6I_BURSTS_NEW (BIT(1)|BIT(4)|BIT(8)|BIT(16))

static const sun6i_dma_config sun6i_a31={
	.channels=16,
	.requests=30,
	.vchans=53,
	.max_drq=31,
	.src_bursts=SUN6I_BURSTS_OLD,
	.dst_bursts=SUN6I_BURSTS_OLD,
	.src_widths=SUN6I_WIDTHS_32,
	.dst_widths=SUN6I_WIDTHS_32,
};
static const sun6i_dma_config sun8i_a23={
	.channels=8,
	.requests=24,
	.vchans=37,
	.max_drq=31,
	.src_bursts=SUN6I_BURSTS_OLD,
	.dst_bursts=SUN6I_BURSTS_OLD,
	.src_widths=SUN6I_WIDTHS_32,
	.dst_widths=SUN6I_WIDTHS_32,
	.autogate=SUN6I_A23_AUTOGATE,
};
static const sun6i_dma_config sun8i_a83t={
	.channels=8,
	.requests=28,
	.vchans=39,
	.max_drq=31,
	.src_bursts=SUN6I_BURSTS_OLD,
	.dst_bursts=SUN6I_BURSTS_OLD,
	.src_widths=SUN6I_WIDTHS_32,
	.dst_widths=SUN6I_WIDTHS_32,
	.autogate=SUN6I_A23_AUTOGATE,
};
static const sun6i_dma_config sun8i_h3={
	.channels=12,
	.requests=27,
	.vchans=34,
	.max_drq=31,
	.src_bursts=SUN6I_BURSTS_NEW,
	.dst_bursts=SUN6I_BURSTS_NEW,
	.src_widths=SUN6I_WIDTHS_64,
	.dst_widths=SUN6I_WIDTHS_64,
	.autogate=SUN6I_H3_AUTOGATE,
	.h3_burst=true,
};
static const sun6i_dma_config sun50i_a64={
	.max_drq=31,
	.src_bursts=SUN6I_BURSTS_NEW,
	.dst_bursts=SUN6I_BURSTS_NEW,
	.src_widths=SUN6I_WIDTHS_64,
	.dst_widths=SUN6I_WIDTHS_64,
	.autogate=SUN6I_H3_AUTOGATE,
	.h3_burst=true,
};
static const sun6i_dma_config sun50i_a100={
	.max_drq=63,
	.src_bursts=SUN6I_BURSTS_NEW,
	.dst_bursts=SUN6I_BURSTS_NEW,
	.src_widths=SUN6I_WIDTHS_64,
	.dst_widths=SUN6I_WIDTHS_64,
	.autogate=SUN6I_H3_AUTOGATE,
	.h3_burst=true,
	.h6_drq=true,
	.h6_mode=true,
	.high_addr=true,
	.mbus_clock=true,
};
static const sun6i_dma_config sun50i_h6={
	.max_drq=63,
	.src_bursts=SUN6I_BURSTS_NEW,
	.dst_bursts=SUN6I_BURSTS_NEW,
	.src_widths=SUN6I_WIDTHS_64,
	.dst_widths=SUN6I_WIDTHS_64,
	.autogate=SUN6I_H3_AUTOGATE,
	.h3_burst=true,
	.h6_drq=true,
	.h6_mode=true,
	.mbus_clock=true,
};
static const sun6i_dma_config sun8i_v3s={
	.channels=8,
	.requests=23,
	.vchans=24,
	.max_drq=31,
	.src_bursts=SUN6I_BURSTS_OLD,
	.dst_bursts=SUN6I_BURSTS_OLD,
	.src_widths=SUN6I_WIDTHS_32,
	.dst_widths=SUN6I_WIDTHS_32,
	.autogate=SUN6I_A23_AUTOGATE,
};

static const of_match sun6i_dma_matches[]={
	{"allwinner,sun6i-a31-dma",&sun6i_a31},
	{"allwinner,sun8i-a23-dma",&sun8i_a23},
	{"allwinner,sun8i-a83t-dma",&sun8i_a83t},
	{"allwinner,sun8i-h3-dma",&sun8i_h3},
	{"allwinner,sun8i-v3s-dma",&sun8i_v3s},
	{"allwinner,sun20i-d1-dma",&sun50i_a100},
	{"allwinner,sun50i-a64-dma",&sun50i_a64},
	{"allwinner,sun50i-a100-dma",&sun50i_a100},
	{"allwinner,sun50i-h6-dma",&sun50i_h6},
	{NULL,NULL},
};

static driver sun6i_dma_driver={
	.id="sun6i-dma",
	.name="Allwinner A31 and later DMA Controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun6i_dma),
	.of=(of_match*)sun6i_dma_matches,
	.probe=sun6i_probe,
	.remove=sun6i_remove,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sun6i_dma_driver);

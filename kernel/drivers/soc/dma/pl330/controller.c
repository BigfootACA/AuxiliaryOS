/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"pl330.h"

static dma_chan*pl330_xlate(dma_device*engine,const uint32_t*args,unsigned count){
	pl330*d=container_of(engine,pl330,engine);
	if(count!=1U||args[0]>=d->peripheral_count||(d->manager_ns&&!(d->peripheral_ns&BIT(args[0]))))return NULL;
	for(unsigned i=0;i<d->channel_count;i++)
		if(!d->channels[i].allocated)return &d->channels[i];
	return NULL;
}

static const dma_device_ops pl330_ops={
	.alloc_chan_resources=pl330_alloc_chan,
	.free_chan_resources=pl330_free_chan,
	.prep_memcpy=pl330_prep_memcpy,
	.config=pl330_config,
	.prep_slave_sg=pl330_prep_slave_sg,
	.prep_dma_cyclic=pl330_prep_dma_cyclic,
	.tx_submit=pl330_submit,
	.issue_pending=pl330_issue_pending,
	.terminate_all=pl330_terminate,
	.pause=pl330_pause,
	.resume=pl330_resume,
	.tx_status=pl330_tx_status,
	.free_descriptor=pl330_free_descriptor,
};

static bool pl330_of_property(const device*dev,const char*name){
	fdt tree=NULL;
	if(dev)tree=of_node_get_fdt((of_node*)&dev->of);
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static uint32_t pl330_component_id(const pl330*d,size_t from_end){
	uint32_t value=0;
	if(!d||d->size<from_end)return 0;
	for(unsigned i=0;i<4U;i++)value|=(mmio_read32(d->base+d->size-from_end+i*4U)&0xffU)<<(i*8U);
	return value;
}

static reset_control*pl330_get_reset(device*dev,const char*name,unsigned index){
	fdt tree=of_node_get_fdt(&dev->of);
	reset_control*control;
	if(!tree||!fdt_getprop(tree,dev->of.node,"resets",NULL)){
		errno=0;
		return NULL;
	}
	errno=0;
	if(fdt_getprop(tree,dev->of.node,"reset-names",NULL))
		return reset_control_get_optional(dev,name);
	control=reset_control_get_index(dev,index);
	if(!control&&(errno==ENOENT||errno==ENODEV))errno=0;
	return control;
}

static int pl330_quiesce_hardware(pl330*d){
	bool reset_safe=false;
	int first=0,r;
	if((pl330_read(d,PL330_DS)&PL330_STATE_MASK)!=PL330_STATE_STOPPED)
		first=pl330_kill(d,true,0);
	for(unsigned i=0;i<d->hw_channel_count;i++){
		if((pl330_read(d,PL330_CS(i))&PL330_STATE_MASK)==PL330_STATE_STOPPED)continue;
		r=pl330_kill(d,false,i);
		if(r&&!first)first=r;
	}
	if(first){
		r=pl330_reset_hardware(d,&reset_safe);
		if(r)return r;
	}
	pl330_write(d,PL330_INTEN,0);
	pl330_write(d,PL330_INTCLR,pl330_count_mask(d->event_count));
	if((pl330_read(d,PL330_FSM)&BIT(0))||(pl330_read(d,PL330_FSC)&pl330_count_mask(d->hw_channel_count)))
		return EIO;
	return 0;
}

static int pl330_stop_worker(pl330*d){
	uintn_t flags;
	int r;
	if(!d->worker)return 0;
	flags=spinlock_lock_irqsave(&d->lock);
	d->worker_stopping=true;
	for(unsigned i=0;i<d->channel_count;i++){
		d->channel_state[i].callback_epoch++;
		d->channel_state[i].cyclic_callbacks=0;
	}
	pl330_wake_worker_locked(d);
	spinlock_unlock_irqrestore(&d->lock,flags);
	do{
		r=task_join(d->worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	d->worker=NULL;
	return 0;
}

int pl330_release_resources(pl330*d){
	int r;
	if(!d)return 0;
	if(d->engine.registered&&(r=dma_unregister_device(&d->engine))!=0)
		return r;
	if(d->base)pl330_write(d,PL330_INTEN,0);
	while(d->irq_count){
		unsigned irq=d->irqs[--d->irq_count];
		irq_disable(irq);
		(void)irq_unregister_handler(irq,pl330_irq,d);
	}
	d->irqs_masked=true;
	if((r=pl330_stop_worker(d))!=0)return r;
	if(d->mcode){
		dma_free_coherent(d->dev,PL330_MCODE_SIZE*d->channel_count,d->mcode,d->mcode_dma);
		d->mcode=NULL;
	}
	if(d->ocp_reset){
		if(d->ocp_reset_deasserted)reset_control_assert(d->ocp_reset);
		reset_control_put(d->ocp_reset);
		d->ocp_reset=NULL;
		d->ocp_reset_deasserted=false;
	}
	if(d->reset){
		if(d->reset_deasserted)reset_control_assert(d->reset);
		reset_control_put(d->reset);
		d->reset=NULL;
		d->reset_deasserted=false;
	}
	if(d->clock){
		if(d->clock_enabled)clk_disable_unprepare(d->clock);
		clk_put(d->clock);
		d->clock=NULL;
		d->clock_enabled=false;
	}
	return 0;
}

int pl330_probe(device*dev){
	pl330*d;
	uint32_t cr0,crd,pid,cid,event_mask,available_events,used_events=0;
	unsigned irq;
	irq_type type;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res))return ENODEV;
	if(unlikely(dev->res->base>(uint64_t)UINTPTR_MAX||dev->res->length<0x1000||dev->res->length>SIZE_MAX))return ENODEV;
	if(unlikely(dev->res->length-1U>(uint64_t)UINTPTR_MAX-dev->res->base))
		return ENODEV;
	memzero(d,sizeof(*d));
	d->dev=dev;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->size=(size_t)dev->res->length;
	spinlock_init(&d->lock);
	mutex_init(&d->control_lock,"pl330-control");
	d->worker_wait=(wait_queue)wait_queue_initiator("pl330-worker");
	d->hardware_available=true;
	if(of_count_u32(&dev->of,"clocks")>=0){
		errno=0;
		d->clock=clk_get(dev,"apb_pclk");
		if(!d->clock){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=clk_prepare_enable(d->clock))!=0)goto fail;
		d->clock_enabled=true;
	}
	errno=0;
	d->reset=pl330_get_reset(dev,"dma",0);
	if(!d->reset&&errno){
		r=errno;
		goto fail;
	}
	if(d->reset){
		if((r=reset_control_deassert(d->reset))!=0)goto fail;
		d->reset_deasserted=true;
	}
	errno=0;
	d->ocp_reset=pl330_get_reset(dev,"dma-ocp",1);
	if(!d->ocp_reset&&errno){
		r=errno;
		goto fail;
	}
	if(d->ocp_reset){
		if((r=reset_control_deassert(d->ocp_reset))!=0)goto fail;
		d->ocp_reset_deasserted=true;
	}
	cr0=pl330_read(d,PL330_CR0);
	crd=pl330_read(d,PL330_CRD);
	d->hw_channel_count=((cr0>>PL330_CR0_CHAN_SHIFT)&PL330_CR0_CHAN_MASK)+1U;
	d->event_count=((cr0>>PL330_CR0_EVENT_SHIFT)&PL330_CR0_EVENT_MASK)+1U;
	d->peripheral_count=(cr0&PL330_CR0_PERIPH_REQ)?
		(((cr0>>PL330_CR0_PERIPH_SHIFT)&PL330_CR0_PERIPH_MASK)+1U):0U;
	d->bus_width=1U<<(crd&PL330_CRD_WIDTH_MASK);
	d->buffer_depth=((crd>>PL330_CRD_DEPTH_SHIFT)&PL330_CRD_DEPTH_MASK)+1U;
	d->manager_ns=(cr0&PL330_CR0_MANAGER_NS)!=0;
	d->irq_ns=pl330_read(d,PL330_CR3);
	d->peripheral_ns=0;
	if(d->peripheral_count)d->peripheral_ns=pl330_read(d,PL330_CR4);
	d->broken_no_flushp=pl330_of_property(dev,"arm,pl330-broken-no-flushp");
	d->periph_burst=pl330_of_property(dev,"arm,pl330-periph-burst");
	pid=pl330_component_id(d,0x20U);
	cid=pl330_component_id(d,0x10U);
	d->needs_barriers=cid!=PL330_AMBA_CID||
		((pid>>PL330_PERIPH_REV_SHIFT)&PL330_PERIPH_REV_MASK)<
		PL330_PERIPH_REV_R1P0;
	if(d->hw_channel_count>PL330_MAX_CHANNELS||d->event_count>PL330_MAX_IRQS||!d->event_count||!d->bus_width||d->bus_width>128U||!d->buffer_depth){
		r=ENOTSUP;
		goto fail;
	}
	if((r=pl330_quiesce_hardware(d))!=0)goto fail;
	event_mask=pl330_count_mask(d->event_count);
	available_events=d->manager_ns?(d->irq_ns&event_mask):event_mask;
	for(unsigned hw=0;hw<d->hw_channel_count;hw++){
		pl330_channel*state;
		unsigned event;
		uint32_t free_events;
		/* Linux uses CR3[channel] to decide which threads a non-secure
		 * manager may expose.  Events are allocated separately from that
		 * channel decision so SEV/INTEN never assume event == channel. */
		if(d->manager_ns&&!(d->irq_ns&BIT(hw)))continue;
		free_events=available_events&~used_events;
		if(!free_events)break;
		for(event=0;event<d->event_count;event++)
			if(free_events&BIT(event))break;
		state=&d->channel_state[d->channel_count];
		d->channels[d->channel_count].dev=dev;
		d->channels[d->channel_count].name="pl330";
		d->channels[d->channel_count].id=d->channel_count;
		d->channels[d->channel_count].private=state;
		state->controller=d;
		state->chan=&d->channels[d->channel_count];
		state->hw_channel=hw;
		state->event=event;
		state->callback_wait=(wait_queue)wait_queue_initiator("pl330-callback");
		d->event_owner[event]=(uint8_t)(d->channel_count+1U);
		used_events|=BIT(event);
		d->channel_count++;
	}
	if(!d->channel_count){
		r=ENOTSUP;
		goto fail;
	}
	d->mcode=dma_alloc_coherent(dev,PL330_MCODE_SIZE*d->channel_count,&d->mcode_dma);
	if(!d->mcode){
		r=ENOMEM;
		goto fail;
	}
	if(d->mcode_dma>UINT32_MAX||PL330_MCODE_SIZE*d->channel_count-1U>UINT32_MAX-d->mcode_dma){
		r=EOVERFLOW;
		goto fail;
	}
	d->engine=(dma_device){
		.name=dev->id,
		.dev=dev,
		.channels=d->channels,
		.channel_count=d->channel_count,
		.ops=&pl330_ops,
		.of_xlate=pl330_xlate,
	};
	d->worker=task_create_kernel_ex("pl330-worker",pl330_worker,d,TASK_PRIORITY_DEFAULT,false);
	if(!d->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(d->worker))!=0){
		task_free(d->worker);
		d->worker=NULL;
		goto fail;
	}
	pl330_write(d,PL330_INTEN,0);
	pl330_write(d,PL330_INTCLR,event_mask);
	for(unsigned i=0;i<PL330_MAX_IRQS;i++){
		if((r=of_irq_get(&dev->of,(int)i,&irq,&type))!=0){
			if(i&&(r==ENOENT||r==ENODEV)){
				r=0;
				break;
			}
			goto fail;
		}
		if((r=irq_register(irq,pl330_irq,d,"pl330"))!=0)goto fail;
		if((r=irq_set_type(irq,type))!=0){
			(void)irq_unregister_handler(irq,pl330_irq,d);
			goto fail;
		}
		irq_disable(irq);
		d->irqs[d->irq_count++]=irq;
	}
	d->irqs_masked=true;
	if((r=dma_register_device(&d->engine))!=0)goto fail;
	/* Registration is complete before any source is unmasked.  Drop stale
	 * events once more and reject a fault that appeared during setup. */
	pl330_write(d,PL330_INTEN,0);
	pl330_write(d,PL330_INTCLR,event_mask);
	if((pl330_read(d,PL330_FSM)&BIT(0))||(pl330_read(d,PL330_FSC)&pl330_count_mask(d->hw_channel_count))){
		r=EIO;
		goto fail;
	}
	for(unsigned i=0;i<d->irq_count;i++)irq_enable(d->irqs[i]);
	d->irqs_masked=false;
	dev_info(
		dev,
		"PL330 DMA: %u/%u accessible channels, %u peripherals, %u-bit bus%s%s",
		d->channel_count,d->hw_channel_count,d->peripheral_count,d->bus_width*8U,
		d->broken_no_flushp?", no-FLUSHP quirk":"",d->periph_burst?", peripheral-burst quirk":""
	);
	return 0;
	fail:
	(void)pl330_release_resources(d);
	return r;
}

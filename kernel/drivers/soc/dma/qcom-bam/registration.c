/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm BAM DMA device lifecycle and registration.
 */

#define TAG "qcom-bam-dma"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"qcom-bam.h"

static dma_chan*bam_xlate(dma_device*engine,const uint32_t*args,unsigned count){
	bam_device*bam=container_of(engine,bam_device,engine);
	if(count!=1U||args[0]>=bam->channel_count)return NULL;
	return &engine->channels[args[0]];
}

static const dma_device_ops bam_ops={
	.alloc_chan_resources=bam_alloc_chan,
	.free_chan_resources=bam_free_chan,
	.config=bam_config,
	.prep_slave_sg=bam_prep_slave_sg,
	.free_descriptor=bam_free_descriptor,
	.tx_submit=bam_submit,
	.issue_pending=bam_issue_pending,
	.terminate_all=bam_terminate,
	.pause=bam_pause,
	.resume=bam_resume,
	.tx_status=bam_tx_status,
};

static void bam_release(bam_device*bam){
	if(!bam)return;
	if(bam->engine.registered)(void)dma_unregister_device(&bam->engine);
	if(bam->irq_registered){
		irq_disable(bam->irq);
		(void)irq_unregister_handler(bam->irq,bam_irq,bam);
		bam->irq_registered=false;
	}
	if(bam->channels)for(unsigned i=0;i<bam->channel_count;i++)
		if(bam->channels[i].fifo)bam_free_chan(&bam->engine.channels[i]);
	free(bam->engine.channels);
	bam->engine.channels=NULL;
	free(bam->channels);
	bam->channels=NULL;
	if(bam->clock){
		clk_disable_unprepare(bam->clock);
		clk_put(bam->clock);
		bam->clock=NULL;
	}
}

/* A BAM another execution environment owns must keep its global state. */
bool bam_owns_global_reset(const bam_device*bam){
	return bam&&!bam->controlled_remotely&&!bam->powered_remotely;
}

static int bam_read_configuration(bam_device*bam){
	uint32_t value;
	bool missing_global_register;
	bool missing_channel_register;
	missing_global_register=!bam_register_valid(bam,0,BAM_REVISION)||!bam_register_valid(bam,0,BAM_NUM_PIPES)||
		!bam_register_valid(bam,0,BAM_IRQ_SRCS_MSK_EE);
	if(missing_global_register)return ERANGE;
	if(!bam->num_ees){
		value=bam_read(bam,0,BAM_REVISION);
		bam->num_ees=(value>>8)&0xfU;
	}
	if(!bam->num_ees||bam->ee>=bam->num_ees)return EINVAL;
	if(!bam->channel_count){
		value=bam_read(bam,0,BAM_NUM_PIPES);
		bam->channel_count=value&0xffU;
	}
	if(!bam->channel_count||bam->channel_count>BAM_MAX_CHANNELS)return E2BIG;
	/* A remotely controlled BAM may map only the pipes this EE uses; those are checked on allocation. */
	missing_channel_register=!bam_register_valid(bam,bam->channel_count-1U,BAM_P_EVNT_DEST_ADDR);
	if(missing_channel_register&&!bam->controlled_remotely)return ERANGE;
	if(bam_owns_global_reset(bam))bam_reset(bam);
	return 0;
}

/* Like Linux remove: stop our pipes, and the BAM itself when this EE owns it. */
static int bam_handoff_stop(device *dev)
{
	bam_device *bam = dev->data;
	uintn_t flags = spinlock_lock_irqsave(&bam->hw_lock);

	for (unsigned int i = 0; i < bam->channel_count; i++) {
		if (!bam->channels[i].configured)
			continue;
		bam_write(bam, i, BAM_P_CTRL, bam_read(bam, i, BAM_P_CTRL) & ~BAM_PIPE_EN);
	}
	if (!bam->controlled_remotely)
		bam_write(bam, 0, BAM_CTRL, bam_read(bam, 0, BAM_CTRL) & ~BAM_EN);
	spinlock_unlock_irqrestore(&bam->hw_lock, flags);
	return 0;
}

static int bam_probe(device*dev){
	bam_device*bam;
	uint32_t value;
	irq_type type;
	int r;
	if(unlikely(!dev))return EINVAL;
	if(unlikely(!dev->data||!dev->of.match||!dev->of.match->data||!dev->res||dev->res->length>SIZE_MAX))return EINVAL;
	bam=dev->data;
	memzero(bam,sizeof(*bam));
	bam->dev=dev;
	bam->base=(uint8_t*)(uintptr_t)dev->res->base;
	bam->size=(size_t)dev->res->length;
	bam->layout=dev->of.match->data;
	spinlock_init(&bam->hw_lock);
	if((r=of_read_u32(&dev->of,"qcom,ee",&bam->ee))!=0)return r;
	bam->controlled_remotely=of_count_u8(&dev->of,"qcom,controlled-remotely")>=0;
	bam->powered_remotely=of_count_u8(&dev->of,"qcom,powered-remotely")>=0;
	if(bam->controlled_remotely||bam->powered_remotely)bam->clock=clk_get_optional(dev,"bam_clk");
	else bam->clock=clk_get(dev,"bam_clk");
	if(!bam->clock&&errno){
		r=errno;
		goto fail;
	}
	if(bam->clock&&(r=clk_prepare_enable(bam->clock))!=0)goto fail;
	if(!bam->clock){
		if((r=of_read_u32(&dev->of,"num-channels",&value))!=0)goto fail;
		bam->channel_count=value;
		if((r=of_read_u32(&dev->of,"qcom,num-ees",&bam->num_ees))!=0)goto fail;
	}
	if((r=bam_read_configuration(bam))!=0)goto fail;
	bam->channels=zalloc((size_t)bam->channel_count*sizeof(*bam->channels));
	if(unlikely(!bam->channels)){
		r=ENOMEM;
		goto fail;
	}
	for(unsigned i=0;i<bam->channel_count;i++){
		bam_channel*channel=&bam->channels[i];
		channel->bam=bam;
		channel->id=i;
		channel->fifo_dma=UINT64_MAX;
		spinlock_init(&channel->lock);
		INIT_WORK(&channel->retire_work,bam_retire_work);
	}
	bam->engine.channels=zalloc((size_t)bam->channel_count*sizeof(*bam->engine.channels));
	if(unlikely(!bam->engine.channels)){
		r=ENOMEM;
		goto fail;
	}
	for(unsigned i=0;i<bam->channel_count;i++){
		bam->engine.channels[i].dev=dev;
		bam->engine.channels[i].name="bam";
		bam->engine.channels[i].private=&bam->channels[i];
	}
	bam->engine.name=dev->id;
	bam->engine.dev=dev;
	bam->engine.channel_count=bam->channel_count;
	bam->engine.ops=&bam_ops;
	bam->engine.of_xlate=bam_xlate;
	if((r=dma_register_device(&bam->engine))!=0)goto fail;
	if((r=of_irq_get(&dev->of,0,&bam->irq,&type))!=0)goto fail;
	if((r=irq_register(bam->irq,bam_irq,bam,"qcom-bam-dma"))!=0)goto fail;
	bam->irq_registered=true;
	if((r=irq_set_type(bam->irq,type))!=0){
		(void)irq_unregister_handler(bam->irq,bam_irq,bam);
		bam->irq_registered=false;
		goto fail;
	}
	irq_enable(bam->irq);
	if((r=device_dma_handoff_register(&bam->handoff,dev,bam_handoff_stop))!=0)goto fail;
	dev_info(bam->dev,"BAM DMA: %u pipes, EE %u/%u",bam->channel_count,bam->ee,bam->num_ees);
	return 0;
fail:
	bam_release(bam);
	return r;
}

static int bam_remove(device*dev){
	bam_device*bam=dev?dev->data:NULL;
	int r;
	if(unlikely(!bam))return EINVAL;
	if(bam->handoff.dev&&(r=device_dma_handoff_unregister(&bam->handoff))!=0)return r;
	if(bam->engine.registered&&(r=dma_unregister_device(&bam->engine))!=0)return r;
	bam_release(bam);
	return 0;
}

#endif
static const of_match bam_of_match[]={
	OF_MATCH("qcom,bam-v1.3.0",bam_v1_3),
	OF_MATCH("qcom,bam-v1.4.0",bam_v1_4),
	OF_MATCH("qcom,bam-v1.7.0",bam_v1_7),
	OF_MATCH("qcom,bam-v1.7.4",bam_v1_7),
	OF_MATCH("qcom,bam-v2.0.0",bam_v2_0),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_bam_acpi,bam_of_match,false);
#else
extern const struct driver_acpi_ops qcom_bam_acpi;

static driver bam_driver={
	.acpi=&qcom_bam_acpi,
	.id="qcom-bam-dma",
	.name="Qualcomm BAM DMA Controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(bam_device),
	.of=(of_match*)bam_of_match,
	.probe=bam_probe,
	.remove=bam_remove,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(bam_driver);
#endif
